#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#else
#include <dirent.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#define _getcwd getcwd
#endif

#include "common.h"
#include "vm/vm.h"
#include "vm/native.h"
#include "compiler/compiler.h"
#include "core/chunk.h"
#include "core/memory.h"
#include "io/fileio.h"

#ifdef _WIN32
/* Included after project headers: windows.h/winnt.h define TokenType,
   which would collide with compiler/scanner.h if included first. */
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

static ToolType detect_tool(const char* program_name) {
    const char* name = program_name;
    const char* p;

    // Find the last path separator
    p = strrchr(name, '/');
    if (p) name = p + 1;
    p = strrchr(name, '\\');
    if (p) name = p + 1;

    // Remove .exe extension on Windows
    size_t len = strlen(name);
    if (len > 4 && strcmp(name + len - 4, ".exe") == 0) {
        len -= 4;
    }

    if (len == 4 && strncmp(name, "jtsc", 4) == 0) return TOOL_JTSC;
    if (len == 5 && strncmp(name, "jtsvm", 5) == 0) return TOOL_JTSVM;
    if (len == 3 && strncmp(name, "jts", 3) == 0) return TOOL_JTS;
    return TOOL_JTS; // Default
}

static void print_version(void) {
    printf("JTS GO version %d.%d.%d\n",
           JTS_VERSION_MAJOR, JTS_VERSION_MINOR, JTS_VERSION_PATCH);
}

static void print_usage(const char* program_name) {
    printf("Usage:\n");
    printf("  jts init                       Create a new JTS GO project in current folder\n");
    printf("  jts new <name>                 Create a new file with starter template\n");
    printf("  jts run <file.jts>             Compile and run a file\n");
    printf("  jts build <file.jts>           Compile to bytecode (.jbc)\n");
    printf("  jts build --exe <file.jts> [out] Build standalone executable (bytecode embedded)\n");
    printf("  jts test [dir]                 Run .jts test files in dir (default: tests)\n");
    printf("  jts fmt <file.jts>             Format a file in place (4-space indent)\n");
    printf("  jts lint <file.jts>            Report warnings for a file\n");
    printf("  jts lsp                        Language server (JSON-RPC over stdio)\n");
    printf("  jts profile <file.jts> [--top N]  Run with call/instruction profiling\n");
    printf("  jts pkg <init|add|list|remove|update>  Manage scroll packages (jts.json)\n");
    printf("  jts bench <file.jts> [--runs N]    Benchmark a script (default 5 runs)\n");
    printf("  jts <file.jts>                 Compile and run (same as run)\n");
    printf("  jts                            Interactive REPL\n");
    printf("\nOptions:\n");
    printf("  --version, -v                  Show version\n");
    printf("  --update, -u                   Update JTS GO to latest version\n");
    printf("  --debug                        Run in debug adapter mode (for IDE integration)\n");
    printf("  --help, -h                     Show this help\n");
    printf("\nExamples:\n");
    printf("  jts init                       Set up a new project\n");
    printf("  jts new calculator             Create calculator.jts\n");
    printf("  jts run main.jts               Run main.jts\n");
    printf("  jts build main.jts             Compile to main.jbc\n");
}

static int run_update(void) {
    printf("Updating JTS GO...\n");
    int result = system("npm update -g @jaytechsolutions/jts-go");
    if (result == 0) {
        printf("Update complete! Run 'jts --version' to verify.\n");
    } else {
        fprintf(stderr, "Update failed. Make sure npm is installed and try again.\n");
        fprintf(stderr, "You can also update manually:\n");
        fprintf(stderr, "  npm install -g @jaytechsolutions/jts-go@latest\n");
    }
    return result;
}

static void setup_vm_dirs(const char* argv0);

#ifndef __EMSCRIPTEN__
#define JTS_EXE_MAGIC 0x5853544Au /* "JTSX" */
#define JTS_EXE_VERSION 1u

static bool get_self_exe_path(char* buf, size_t cap, const char* argv0) {
#ifdef _WIN32
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
    return n > 0 && n < cap;
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n > 0) { buf[n] = '\0'; return true; }
    if (argv0 != NULL && argv0[0] != '\0') { snprintf(buf, cap, "%s", argv0); return true; }
    return false;
#endif
}

/* If this executable carries an embedded .jbc payload (built with
   `jts build --exe`), run it and return the process exit code.
   Returns -1 when no embedded payload is present. */
static int try_run_embedded(int argc, const char* argv[]) {
    char exe_path[1024];
    if (!get_self_exe_path(exe_path, sizeof(exe_path), argc > 0 ? argv[0] : NULL)) return -1;
    FILE* self = fopen(exe_path, "rb");
    if (self == NULL) return -1;
    if (fseek(self, 0, SEEK_END) != 0) { fclose(self); return -1; }
    long total = ftell(self);
    if (total <= 16) { fclose(self); return -1; }
    if (fseek(self, total - 16, SEEK_SET) != 0) { fclose(self); return -1; }
    uint64_t payload_size = 0;
    uint32_t magic = 0, version = 0;
    if (fread(&payload_size, sizeof(uint64_t), 1, self) != 1 ||
        fread(&magic, sizeof(uint32_t), 1, self) != 1 ||
        fread(&version, sizeof(uint32_t), 1, self) != 1) { fclose(self); return -1; }
    if (magic != JTS_EXE_MAGIC || version != JTS_EXE_VERSION ||
        payload_size == 0 || payload_size > (uint64_t)(total - 16)) {
        fclose(self);
        return -1;
    }
    /* Embedded payload present: stage it in an anonymous temp stream. */
    FILE* payload = tmpfile();
    if (payload == NULL) { fclose(self); return 74; }
    if (fseek(self, total - 16 - (long)payload_size, SEEK_SET) != 0) {
        fclose(self); fclose(payload); return 74;
    }
    uint64_t remaining = payload_size;
    unsigned char buf[8192];
    while (remaining > 0) {
        size_t want = remaining > sizeof(buf) ? sizeof(buf) : (size_t)remaining;
        size_t got = fread(buf, 1, want, self);
        if (got == 0 || fwrite(buf, 1, got, payload) != got) {
            fclose(self); fclose(payload); return 74;
        }
        remaining -= got;
    }
    rewind(payload);
    fclose(self);

    setup_vm_dirs(exe_path);
    const char** script_argv = (const char**)calloc((size_t)argc + 2, sizeof(char*));
    int n = 0;
    script_argv[n++] = argv[0];
    script_argv[n++] = exe_path;
    for (int i = 1; i < argc; i++) script_argv[n++] = argv[i];
    script_argv[n] = NULL;
    set_program_args(n, script_argv);

    Chunk chunk;
    init_chunk(&chunk);
    init_vm();
    if (!load_bytecode_stream(payload, &chunk)) {
        fprintf(stderr, "Failed to load embedded bytecode\n");
        fclose(payload);
        free_vm();
        free_chunk(&chunk);
        free((void*)script_argv);
        return 65;
    }
    fclose(payload);
    ObjFunction* function = new_function();
    function->chunk = chunk;
    init_chunk(&chunk); /* ownership transferred to function */
    push(OBJ_VAL(function));
    vm_call(OBJ_VAL(function), 0);
    InterpretResult result = vm_exec();
    free_vm();
    free_chunk(&chunk);
    free((void*)script_argv);
    if (result == INTERPRET_RUNTIME_ERROR) return 70;
    if (result == INTERPRET_COMPILE_ERROR) return 65;
    return 0;
}
#else
static int try_run_embedded(int argc, const char* argv[]) {
    (void)argc; (void)argv;
    return -1;
}
#endif

static void repl(void) {
    print_version();
    printf("Type 'exit' or 'quit' to leave.\n\n");
    fflush(stdout);

    init_vm();

    char line[2048];
    for (;;) {
        printf("jts> ");
        fflush(stdout);
        if (fgets(line, sizeof(line), stdin) == NULL) {
            printf("\n");
            break;
        }

        // Remove newline
        size_t len = strlen(line);
        if (len > 0 && line[len - 1] == '\n') {
            line[--len] = '\0';
        }

        if (len == 0) continue;
        if (strcmp(line, "exit") == 0 || strcmp(line, "quit") == 0) break;

        InterpretResult result = interpret(line);
        if (result == INTERPRET_COMPILE_ERROR) {
            printf("Compile error.\n");
        } else if (result == INTERPRET_RUNTIME_ERROR) {
            printf("Runtime error.\n");
        }
        fflush(stdout);
    }

    free_vm();
}

static void setup_vm_dirs(const char* argv0) {
    char program_dir[1024];
    _getcwd(program_dir, sizeof(program_dir));

    char install_dir[1024] = "";
    if (argv0 != NULL && argv0[0] != '\0') {
        char exe[1024];
        snprintf(exe, sizeof(exe), "%s", argv0);
        if (strchr(exe, '/') == NULL && strchr(exe, '\\') == NULL && strchr(exe, ':') == NULL) {
            char tmp[2048];
            snprintf(tmp, sizeof(tmp), "%s\\%s", program_dir, exe);
            snprintf(exe, sizeof(exe), "%s", tmp);
        }
        char* slash = strrchr(exe, '\\');
        char* fslash = strrchr(exe, '/');
        char* last = (slash > fslash) ? slash : fslash;
        if (last != NULL) {
            *last = '\0';
            snprintf(install_dir, sizeof(install_dir), "%s", exe);
        }
    }
    vm_set_dirs(program_dir, install_dir);
}

static void set_script_program_dir(const char* path) {
    char dir[1024];
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    char* slash = strrchr(tmp, '\\');
    char* fslash = strrchr(tmp, '/');
    char* last = (slash > fslash) ? slash : fslash;
    if (last != NULL) {
        *last = '\0';
        snprintf(dir, sizeof(dir), "%s", tmp);
        vm_set_dirs(dir, vm.install_dir);
    }
}

static void run_file(const char* path, ToolType tool) {
    set_script_program_dir(path);
    // Extract the base name without extension for .jbc path
    char jbc_path[1024];
    strncpy(jbc_path, path, sizeof(jbc_path) - 1);
    jbc_path[sizeof(jbc_path) - 1] = '\0';

    // Replace .jts with .jbc
    size_t path_len = strlen(jbc_path);
    if (path_len > 4 && strcmp(jbc_path + path_len - 4, ".jts") == 0) {
        strcpy(jbc_path + path_len - 4, ".jbc");
    }

    if (tool == TOOL_JTSC) {
        // Compile only
        char* source = read_file(path);
        init_vm();

        Chunk chunk;
        init_chunk(&chunk);

        if (compile(source, &chunk)) {
            if (save_bytecode(&chunk, jbc_path)) {
                printf("Compiled '%s' -> '%s'\n", path, jbc_path);
            } else {
                fprintf(stderr, "Failed to write bytecode to '%s'\n", jbc_path);
            }
        } else {
            fprintf(stderr, "Compilation failed.\n");
        }

        free_chunk(&chunk);
        free_vm();
        free_file(source);

    } else if (tool == TOOL_JTSVM) {
        // Check if it's a .jbc file
        size_t path_len = strlen(path);
        if (path_len > 4 && strcmp(path + path_len - 4, ".jbc") == 0) {
            // Load and run bytecode directly
            Chunk chunk;
            init_chunk(&chunk);
            init_vm();

            if (load_bytecode(&chunk, path)) {
                ObjFunction* function = new_function();
                function->chunk = chunk;
                init_chunk(&chunk); /* ownership transferred to function */
                push(OBJ_VAL(function));
                vm_call(OBJ_VAL(function), 0);
                InterpretResult result = vm_exec();
                free_vm();
                free_chunk(&chunk);
                if (result == INTERPRET_RUNTIME_ERROR) {
                    fprintf(stderr, "Runtime error.\n");
                    exit(70);
                }
            } else {
                fprintf(stderr, "Failed to load bytecode file '%s'\n", path);
                free_vm();
                free_chunk(&chunk);
                exit(65);
            }
        } else {
            // Treat as source file, compile and run
            char* source = read_file(path);
            init_vm();
            InterpretResult result = interpret(source);
            free_vm();
            free_file(source);

            if (result == INTERPRET_COMPILE_ERROR) {
                fprintf(stderr, "Compilation failed.\n");
                exit(65);
            } else if (result == INTERPRET_RUNTIME_ERROR) {
                fprintf(stderr, "Runtime error.\n");
                exit(70);
            }
        }

    } else if (path_len > 4 && strcmp(path + path_len - 4, ".jbc") == 0) {
        // TOOL_JTS with a .jbc file: load and run bytecode directly
        Chunk chunk;
        init_chunk(&chunk);
        init_vm();
        if (!load_bytecode(&chunk, path)) {
            fprintf(stderr, "Failed to load bytecode file '%s'\n", path);
            free_vm();
            free_chunk(&chunk);
            exit(65);
        }
        ObjFunction* function = new_function();
        function->chunk = chunk;
        init_chunk(&chunk); /* ownership transferred to function */
        push(OBJ_VAL(function));
        vm_call(OBJ_VAL(function), 0);
        InterpretResult result = vm_exec();
        free_vm();
        free_chunk(&chunk);
        if (result == INTERPRET_RUNTIME_ERROR) {
            fprintf(stderr, "Runtime error.\n");
            exit(70);
        }
    } else {
        // TOOL_JTS: compile and run
        char* source = read_file(path);

        init_vm();
        InterpretResult result = interpret(source);
        if (result == INTERPRET_COMPILE_ERROR) {
            fprintf(stderr, "Compilation failed.\n");
            free_file(source);
            exit(65);
        } else if (result == INTERPRET_RUNTIME_ERROR) {
            fprintf(stderr, "Runtime error.\n");
            free_file(source);
            exit(70);
        }

        free_vm();
        free_file(source);
    }
}

static double profile_now_ms(void) {
#if defined(_WIN32) && !defined(__EMSCRIPTEN__)
    static LARGE_INTEGER freq;
    LARGE_INTEGER now;
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    return (double)now.QuadPart * 1000.0 / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
#endif
}

static int profile_run_file(const char* path, int top_limit) {
    set_script_program_dir(path);
    size_t path_len = strlen(path);
    double start_ms = profile_now_ms();
    InterpretResult result;
    if (path_len > 4 && strcmp(path + path_len - 4, ".jbc") == 0) {
        Chunk chunk;
        init_chunk(&chunk);
        init_vm();
        vm_profile_set_enabled(true);
        if (!load_bytecode(&chunk, path)) {
            fprintf(stderr, "Failed to load bytecode file '%s'\n", path);
            free_vm();
            free_chunk(&chunk);
            return 65;
        }
        ObjFunction* function = new_function();
        function->chunk = chunk;
        init_chunk(&chunk);
        push(OBJ_VAL(function));
        vm_call(OBJ_VAL(function), 0);
        result = vm_exec();
        if (result != INTERPRET_COMPILE_ERROR) {
            char* report = vm_profile_report_top(top_limit);
            if (report != NULL) { printf("%s", report); free(report); }
            double elapsed_ms = profile_now_ms() - start_ms;
            printf("Elapsed: %.3f ms\n", elapsed_ms);
        }
        free_vm();
        free_chunk(&chunk);
    } else {
        char* source = read_file(path);
        init_vm();
        vm_profile_set_enabled(true);
        result = interpret(source);
        if (result == INTERPRET_COMPILE_ERROR) {
            fprintf(stderr, "Compilation failed.\n");
            free_vm();
            free_file(source);
            return 65;
        }
        char* report = vm_profile_report_top(top_limit);
        if (report != NULL) { printf("%s", report); free(report); }
        double elapsed_ms = profile_now_ms() - start_ms;
        printf("Elapsed: %.3f ms\n", elapsed_ms);
        free_vm();
        free_file(source);
    }
    if (result == INTERPRET_RUNTIME_ERROR) return 70;
    if (result == INTERPRET_COMPILE_ERROR) return 65;
    return 0;
}

static int bench_run_file(const char* path, int runs) {
    set_script_program_dir(path);
    char* source = read_file(path);
    double best = 0.0;
    double total = 0.0;
    int completed = 0;
    for (int r = 0; r < runs; r++) {
        double t0 = profile_now_ms();
        init_vm();
        InterpretResult result = interpret(source);
        free_vm();
        double dt = profile_now_ms() - t0;
        if (result == INTERPRET_COMPILE_ERROR) {
            fprintf(stderr, "Compilation failed.\n");
            free_file(source);
            return 65;
        }
        printf("Run %d: %.3f ms\n", r + 1, dt);
        fflush(stdout);
        if (result == INTERPRET_RUNTIME_ERROR) {
            fprintf(stderr, "Runtime error on run %d.\n", r + 1);
            free_file(source);
            return 70;
        }
        if (completed == 0 || dt < best) best = dt;
        total += dt;
        completed++;
    }
    printf("Runs: %d  Best: %.3f ms  Average: %.3f ms\n",
           completed, best, completed > 0 ? total / (double)completed : 0.0);
    free_file(source);
    return 0;
}

#ifndef __EMSCRIPTEN__
static int build_exe(const char* input, const char* output_opt, const char* argv0) {
    char output[1024];
    if (output_opt != NULL) {
        snprintf(output, sizeof(output), "%s", output_opt);
    } else {
        snprintf(output, sizeof(output), "%s", input);
        size_t olen = strlen(output);
        if (olen > 4 && strcmp(output + olen - 4, ".jts") == 0) output[olen - 4] = '\0';
        strncat(output, ".exe", sizeof(output) - strlen(output) - 1);
    }
    char temp_path[1100];
    snprintf(temp_path, sizeof(temp_path), "%s.jbcpart", output);

    char* source = read_file(input);
    init_vm();
    Chunk chunk;
    init_chunk(&chunk);
    if (!compile(source, &chunk)) {
        fprintf(stderr, "Compilation failed.\n");
        free_chunk(&chunk);
        free_vm();
        free_file(source);
        return 65;
    }
    bool saved = save_bytecode(&chunk, temp_path);
    free_chunk(&chunk);
    free_vm();
    free_file(source);
    if (!saved) return 74;

    FILE* tf = fopen(temp_path, "rb");
    if (tf == NULL) return 74;
    fseek(tf, 0, SEEK_END);
    uint64_t payload_size = (uint64_t)ftell(tf);
    rewind(tf);

    char self_path[1024];
    if (!get_self_exe_path(self_path, sizeof(self_path), argv0)) {
        fprintf(stderr, "Cannot locate running executable to embed into.\n");
        fclose(tf);
        remove(temp_path);
        return 74;
    }
    if (strcmp(self_path, output) == 0) {
        fprintf(stderr, "Output would overwrite the running executable.\n");
        fclose(tf);
        remove(temp_path);
        return 1;
    }

    FILE* in = fopen(self_path, "rb");
    FILE* out = fopen(output, "wb");
    if (in == NULL || out == NULL) {
        fprintf(stderr, "Cannot create standalone executable '%s'.\n", output);
        if (in) fclose(in);
        if (out) fclose(out);
        fclose(tf);
        remove(temp_path);
        return 74;
    }
    unsigned char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, got, out) != got) {
            fclose(in); fclose(out); fclose(tf); remove(temp_path);
            return 74;
        }
    }
    fclose(in);
    while ((got = fread(buf, 1, sizeof(buf), tf)) > 0) {
        if (fwrite(buf, 1, got, out) != got) {
            fclose(out); fclose(tf); remove(temp_path);
            return 74;
        }
    }
    uint32_t magic = JTS_EXE_MAGIC;
    uint32_t version = JTS_EXE_VERSION;
    fwrite(&payload_size, sizeof(uint64_t), 1, out);
    fwrite(&magic, sizeof(uint32_t), 1, out);
    fwrite(&version, sizeof(uint32_t), 1, out);
    fclose(out);
    fclose(tf);
    remove(temp_path);
#ifndef _WIN32
    chmod(output, 0755);
#endif
    printf("Built standalone executable '%s'\n", output);
    return 0;
}
#endif

static int jts_fmt_file(const char* path) {
    char* source = read_file(path);
    size_t len = strlen(source);
    char* out = (char*)malloc(len * 2 + 64);
    if (out == NULL) { free_file(source); return 74; }
    size_t pos = 0;
    int level = 0;
    size_t i = 0;
    while (i < len) {
        size_t line_start = i;
        while (i < len && source[i] != '\n') i++;
        size_t line_end = i; /* exclusive of \n */
        if (i < len) i++; /* skip \n */
        size_t s = line_start, e = line_end;
        if (e > s && source[e - 1] == '\r') e--;
        while (s < e && (source[s] == ' ' || source[s] == '\t')) s++;
        while (e > s && (source[e - 1] == ' ' || source[e - 1] == '\t')) e--;
        if (s >= e) {
            out[pos++] = '\n';
            continue;
        }
        char first_word[32];
        size_t wlen = 0;
        while (s + wlen < e && wlen < sizeof(first_word) - 1 &&
               ((source[s + wlen] >= 'a' && source[s + wlen] <= 'z') ||
                (source[s + wlen] >= 'A' && source[s + wlen] <= 'Z') ||
                source[s + wlen] == '_')) {
            first_word[wlen] = source[s + wlen];
            wlen++;
        }
        first_word[wlen] = '\0';
        bool dedent = strcmp(first_word, "end") == 0 || strcmp(first_word, "else") == 0 ||
                      strcmp(first_word, "elif") == 0 || strcmp(first_word, "catch") == 0 ||
                      strcmp(first_word, "finally") == 0;
        if (dedent && level > 0) level--;
        for (int sp = 0; sp < level * 4; sp++) out[pos++] = ' ';
        memcpy(out + pos, source + s, e - s);
        pos += e - s;
        out[pos++] = '\n';
        bool opener = strcmp(first_word, "func") == 0 || strcmp(first_word, "if") == 0 ||
                      strcmp(first_word, "for") == 0 || strcmp(first_word, "while") == 0 ||
                      strcmp(first_word, "try") == 0 || strcmp(first_word, "class") == 0 ||
                      strcmp(first_word, "else") == 0 || strcmp(first_word, "elif") == 0 ||
                      strcmp(first_word, "catch") == 0 || strcmp(first_word, "finally") == 0;
        if (opener) level++;
    }
    out[pos] = '\0';
    /* A file of only newlines etc. still gets written back normalized. */
    FILE* f = fopen(path, "wb");
    if (f == NULL) {
        fprintf(stderr, "JTS GO: Cannot write '%s'\n", path);
        free(out);
        free_file(source);
        return 74;
    }
    fwrite(out, 1, pos, f);
    fclose(f);
    free(out);
    free_file(source);
    printf("Formatted %s\n", path);
    return 0;
}

static bool line_contains(const char* source, size_t s, size_t e, const char* needle) {
    size_t nl = strlen(needle);
    if (nl == 0 || e - s < nl) return false;
    for (size_t i = s; i + nl <= e; i++) {
        if (memcmp(source + i, needle, nl) == 0) return true;
    }
    return false;
}

static int jts_lint_file(const char* path) {
    char* source = read_file(path);
    size_t len = strlen(source);
    int warnings = 0;
    int line_no = 1;
    size_t i = 0;
    while (i < len) {
        size_t s = i;
        while (i < len && source[i] != '\n') i++;
        size_t e = i; /* exclusive of \n */
        if (i < len) i++;
        size_t content_end = e;
        if (content_end > s && source[content_end - 1] == '\r') content_end--;
        if (content_end > s && (source[content_end - 1] == ' ' || source[content_end - 1] == '\t')) {
            printf("%s:%d: warning: trailing whitespace\n", path, line_no);
            warnings++;
        }
        if (s < content_end && source[s] == '\t') {
            printf("%s:%d: warning: leading tab (prefer spaces)\n", path, line_no);
            warnings++;
        }
        if (content_end - s > 100) {
            printf("%s:%d: warning: line longer than 100 characters\n", path, line_no);
            warnings++;
        }
        if (line_contains(source, s, content_end, "print(")) {
            printf("%s:%d: warning: use say() instead of print()\n", path, line_no);
            warnings++;
        }
        if (line_contains(source, s, content_end, "TODO") || line_contains(source, s, content_end, "FIXME")) {
            printf("%s:%d: warning: TODO/FIXME marker\n", path, line_no);
            warnings++;
        }
        line_no++;
    }
    if (len > 0 && source[len - 1] != '\n') {
        printf("%s:%d: warning: file does not end with a newline\n", path, line_no - 1 > 0 ? line_no - 1 : 1);
        warnings++;
    }
    printf("%s: %d warning(s)\n", path, warnings);
    free_file(source);
    return 0;
}

/* ---- LSP-lite server (jts lsp): JSON-RPC over stdio ----
   Supports initialize/shutdown/exit, didOpen/didChange/didClose with
   compile diagnostics, completion, hover and definition over full-sync
   documents. Offsets use byte columns (ASCII-accurate). */
typedef struct {
    char* buf;
    size_t len, cap;
} StrBuf;

static void sb_init(StrBuf* sb) { sb->buf = NULL; sb->len = 0; sb->cap = 0; }
static void sb_free(StrBuf* sb) { free(sb->buf); sb->buf = NULL; sb->len = sb->cap = 0; }
static void sb_reserve(StrBuf* sb, size_t extra) {
    if (sb->len + extra + 1 > sb->cap) {
        size_t ncap = sb->cap < 256 ? 256 : sb->cap * 2;
        while (ncap < sb->len + extra + 1) ncap *= 2;
        sb->buf = (char*)realloc(sb->buf, ncap);
        sb->cap = ncap;
    }
}
static void sb_putn(StrBuf* sb, const char* s, size_t n) {
    sb_reserve(sb, n);
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}
static void sb_puts(StrBuf* sb, const char* s) { sb_putn(sb, s, strlen(s)); }
static void sb_printf(StrBuf* sb, const char* fmt, ...) {
    char tmp[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, args);
    va_end(args);
    sb_puts(sb, tmp);
}
static void sb_putc(StrBuf* sb, char c) { sb_putn(sb, &c, 1); }

static void sb_put_json_escaped(StrBuf* sb, const char* s, int len) {
    sb_putc(sb, '"');
    for (int i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') sb_puts(sb, "\\\"");
        else if (c == '\\') sb_puts(sb, "\\\\");
        else if (c == '\n') sb_puts(sb, "\\n");
        else if (c == '\r') sb_puts(sb, "\\r");
        else if (c == '\t') sb_puts(sb, "\\t");
        else if (c < 0x20) sb_printf(sb, "\\u%04x", c);
        else sb_putc(sb, (char)c);
    }
    sb_putc(sb, '"');
}

/* Parse a JSON string starting at s[pos]=='"'. Appends decoded bytes to out.
   Returns position just past closing quote, or -1 on malformed input. */
static int json_parse_string_at(const char* s, int len, int pos, StrBuf* out) {
    if (pos >= len || s[pos] != '"') return -1;
    pos++;
    while (pos < len) {
        char c = s[pos++];
        if (c == '"') return pos;
        if (c == '\\') {
            if (pos >= len) return -1;
            char e = s[pos++];
            switch (e) {
                case '"': sb_putc(out, '"'); break;
                case '\\': sb_putc(out, '\\'); break;
                case '/': sb_putc(out, '/'); break;
                case 'b': sb_putc(out, '\b'); break;
                case 'f': sb_putc(out, '\f'); break;
                case 'n': sb_putc(out, '\n'); break;
                case 'r': sb_putc(out, '\r'); break;
                case 't': sb_putc(out, '\t'); break;
                case 'u': {
                    if (pos + 4 > len) return -1;
                    int cp = 0;
                    for (int k = 0; k < 4; k++) {
                        char h = s[pos++];
                        cp *= 16;
                        if (h >= '0' && h <= '9') cp += h - '0';
                        else if (h >= 'a' && h <= 'f') cp += h - 'a' + 10;
                        else if (h >= 'A' && h <= 'F') cp += h - 'A' + 10;
                        else return -1;
                    }
                    if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= len &&
                        s[pos] == '\\' && s[pos + 1] == 'u') {
                        pos += 2;
                        int lo = 0;
                        bool okhex = true;
                        for (int k = 0; k < 4; k++) {
                            char h = s[pos++];
                            lo *= 16;
                            if (h >= '0' && h <= '9') lo += h - '0';
                            else if (h >= 'a' && h <= 'f') lo += h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') lo += h - 'A' + 10;
                            else { okhex = false; break; }
                        }
                        if (okhex && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    char enc[4];
                    int en = jts_utf8_encode(enc, cp);
                    sb_putn(out, enc, (size_t)en);
                    break;
                }
                default: sb_putc(out, e); break;
            }
        } else {
            sb_putc(out, c);
        }
    }
    return -1;
}

static int json_find_key(const char* s, int len, const char* key, int from, bool last) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    int plen = (int)strlen(pat);
    int found = -1;
    for (int i = from; i + plen <= len; i++) {
        if (memcmp(s + i, pat, (size_t)plen) == 0) {
            if (!last) return i;
            found = i;
        }
    }
    return found;
}

/* Decoded string value for "key": ... ; caller frees. NULL if absent. from/last select occurrence range. */
static char* json_get_string_field(const char* s, int len, const char* key, int from, bool last) {
    int kpos = json_find_key(s, len, key, from, last);
    if (kpos < 0) return NULL;
    int pos = kpos + (int)strlen(key) + 2;
    while (pos < len && (s[pos] == ' ' || s[pos] == ':' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) pos++;
    StrBuf out;
    sb_init(&out);
    int endpos = json_parse_string_at(s, len, pos, &out);
    if (endpos < 0) { sb_free(&out); return NULL; }
    if (out.buf == NULL) { sb_init(&out); sb_puts(&out, ""); }
    return out.buf;
}

static bool json_get_int_field_after(const char* s, int len, const char* key, int from, int* out) {
    int kpos = json_find_key(s, len, key, from, false);
    if (kpos < 0) return false;
    int pos = kpos + (int)strlen(key) + 2;
    while (pos < len && !(s[pos] == '-' || (s[pos] >= '0' && s[pos] <= '9'))) pos++;
    if (pos >= len) return false;
    *out = atoi(s + pos);
    return true;
}

/* Raw id token (number literal or quoted string) copied verbatim; NULL if absent. */
static char* json_get_id_raw(const char* s, int len) {
    int kpos = json_find_key(s, len, "id", 0, false);
    if (kpos < 0) return NULL;
    int pos = kpos + 4;
    while (pos < len && s[pos] != ':') pos++;
    if (pos >= len) return NULL;
    pos++;
    while (pos < len && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r')) pos++;
    if (pos >= len) return NULL;
    int start = pos;
    if (s[pos] == '"') {
        StrBuf tmp;
        sb_init(&tmp);
        int endpos = json_parse_string_at(s, len, pos, &tmp);
        sb_free(&tmp);
        if (endpos < 0) return NULL;
        pos = endpos;
    } else {
        while (pos < len && s[pos] != ',' && s[pos] != '}' && s[pos] != ' ' && s[pos] != '\n' && s[pos] != '\r' && s[pos] != '\t') pos++;
    }
    int n = pos - start;
    char* raw = (char*)malloc((size_t)n + 1);
    memcpy(raw, s + start, (size_t)n);
    raw[n] = '\0';
    return raw;
}

typedef struct {
    char* uri;
    char* text;
} LspDoc;

static LspDoc* lsp_docs = NULL;
static int lsp_doc_count = 0, lsp_doc_capacity = 0;

static LspDoc* lsp_find_doc(const char* uri) {
    for (int i = 0; i < lsp_doc_count; i++) {
        if (strcmp(lsp_docs[i].uri, uri) == 0) return &lsp_docs[i];
    }
    return NULL;
}

static void lsp_set_doc(const char* uri, const char* text) {
    LspDoc* doc = lsp_find_doc(uri);
    if (doc == NULL) {
        if (lsp_doc_count == lsp_doc_capacity) {
            lsp_doc_capacity = lsp_doc_capacity < 8 ? 8 : lsp_doc_capacity * 2;
            lsp_docs = (LspDoc*)realloc(lsp_docs, sizeof(LspDoc) * (size_t)lsp_doc_capacity);
        }
        doc = &lsp_docs[lsp_doc_count++];
        doc->uri = NULL;
        doc->text = NULL;
    }
    free(doc->uri);
    free(doc->text);
    doc->uri = (char*)malloc(strlen(uri) + 1);
    strcpy(doc->uri, uri);
    doc->text = (char*)malloc(strlen(text) + 1);
    strcpy(doc->text, text);
}

static void lsp_remove_doc(const char* uri) {
    for (int i = 0; i < lsp_doc_count; i++) {
        if (strcmp(lsp_docs[i].uri, uri) == 0) {
            free(lsp_docs[i].uri);
            free(lsp_docs[i].text);
            memmove(&lsp_docs[i], &lsp_docs[i + 1], sizeof(LspDoc) * (size_t)(lsp_doc_count - i - 1));
            lsp_doc_count--;
            return;
        }
    }
}

static void lsp_send(const char* payload) {
    fprintf(stdout, "Content-Length: %zu\r\n\r\n", strlen(payload));
    fwrite(payload, 1, strlen(payload), stdout);
    fflush(stdout);
}

static void lsp_publish_diagnostics(const char* uri, const char* source) {
    bool ok = true;
    if (source != NULL) {
        init_vm();
        Chunk chunk;
        init_chunk(&chunk);
        ok = compile(source, &chunk);
        free_chunk(&chunk);
        free_vm();
    }
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
    sb_put_json_escaped(&sb, uri, (int)strlen(uri));
    sb_puts(&sb, ",\"diagnostics\":[");
    int count = ok ? 0 : (jts_compile_error_count > 0 ? jts_compile_error_count : 1);
    for (int i = 0; i < count; i++) {
        int line = ok ? 1 : (i < jts_compile_error_count ? jts_compile_error_lines[i] : 1);
        const char* msg = ok ? "" : (i < jts_compile_error_count ? jts_compile_error_messages[i] : "Compilation failed");
        if (line < 1) line = 1;
        if (i > 0) sb_putc(&sb, ',');
        sb_printf(&sb, "{\"range\":{\"start\":{\"line\":%d,\"character\":0},\"end\":{\"line\":%d,\"character\":1}},\"severity\":1,\"source\":\"jts-lsp\",\"message\":", line - 1, line - 1);
        sb_put_json_escaped(&sb, msg, (int)strlen(msg));
        sb_putc(&sb, '}');
    }
    sb_puts(&sb, "]}}");
    lsp_send(sb.buf);
    sb_free(&sb);
}

typedef struct {
    char* name;
    char* sig;
    int line;
    int kind;
} LspSymbol;

static bool lsp_is_word_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

static bool lsp_starts_word(const char* s, const char* word) {
    size_t wl = strlen(word);
    if (strncmp(s, word, wl) != 0) return false;
    char c = s[wl];
    return c == '\0' || c == ' ' || c == '\t' || c == '(' || c == '\n' || c == '\r';
}

static int lsp_collect_symbols(const char* text, LspSymbol** out_symbols) {
    LspSymbol* syms = NULL;
    int count = 0, capacity = 0;
    int line_no = 0;
    const char* p = text;
    while (*p != '\0') {
        const char* line_start = p;
        while (*p != '\0' && *p != '\n') p++;
        int line_len = (int)(p - line_start);
        if (*p == '\n') p++;
        char* line = (char*)malloc((size_t)line_len + 1);
        memcpy(line, line_start, (size_t)line_len);
        line[line_len] = '\0';
        char* t = line;
        while (*t == ' ' || *t == '\t' || *t == '\r') t++;
        char* trimmed_end = t + strlen(t);
        while (trimmed_end > t && (trimmed_end[-1] == ' ' || trimmed_end[-1] == '\t' || trimmed_end[-1] == '\r')) trimmed_end--;
        *trimmed_end = '\0';
        const char* kind_at = NULL;
        int kind = 0;
        const char* name_at = NULL;
        char* scan = t;
        /* strip method modifiers */
        for (;;) {
            if (lsp_starts_word(scan, "private")) scan += 7;
            else if (lsp_starts_word(scan, "protected")) scan += 9;
            else if (lsp_starts_word(scan, "public")) scan += 6;
            else if (lsp_starts_word(scan, "virtual")) scan += 7;
            else if (lsp_starts_word(scan, "override")) scan += 8;
            else if (lsp_starts_word(scan, "abstract")) scan += 8;
            else break;
            while (*scan == ' ' || *scan == '\t') scan++;
        }
        if (lsp_starts_word(scan, "func")) {
            name_at = scan + 4;
            while (*name_at == ' ' || *name_at == '\t') name_at++;
            kind_at = scan;
            kind = 3;
        } else if (lsp_starts_word(scan, "class")) {
            name_at = scan + 5;
            while (*name_at == ' ' || *name_at == '\t') name_at++;
            kind_at = scan;
            kind = 7;
        } else if (lsp_starts_word(scan, "namespace")) {
            name_at = scan + 9;
            while (*name_at == ' ' || *name_at == '\t') name_at++;
            kind_at = scan;
            kind = 9;
        } else if (lsp_is_word_char(scan[0]) && !(scan[0] >= '0' && scan[0] <= '9')) {
            const char* q = scan;
            while (lsp_is_word_char(*q)) q++;
            const char* r = q;
            while (*r == ' ' || *r == '\t') r++;
            if (*r == '=' && r[1] != '=') {
                static const char* kws[] = {"if", "else", "elif", "while", "for", "return", "func", "class", NULL};
                bool is_kw = false;
                for (int k = 0; kws[k] != NULL; k++) if ((int)strlen(kws[k]) == (int)(q - scan) && memcmp(scan, kws[k], (size_t)(q - scan)) == 0) is_kw = true;
                if (!is_kw) {
                    name_at = scan;
                    kind_at = scan;
                    kind = 6;
                }
            }
        }
        if (name_at != NULL && lsp_is_word_char(name_at[0])) {
            const char* nend = name_at;
            while (lsp_is_word_char(*nend)) nend++;
            if (count == capacity) {
                capacity = capacity < 16 ? 16 : capacity * 2;
                syms = (LspSymbol*)realloc(syms, sizeof(LspSymbol) * (size_t)capacity);
            }
            syms[count].name = (char*)malloc((size_t)(nend - name_at) + 1);
            memcpy(syms[count].name, name_at, (size_t)(nend - name_at));
            syms[count].name[nend - name_at] = '\0';
            syms[count].sig = (char*)malloc(strlen(kind_at) + 1);
            strcpy(syms[count].sig, kind_at);
            syms[count].line = line_no;
            syms[count].kind = kind;
            count++;
        }
        free(line);
        line_no++;
    }
    *out_symbols = syms;
    return count;
}

static void lsp_free_symbols(LspSymbol* syms, int count) {
    for (int i = 0; i < count; i++) {
        free(syms[i].name);
        free(syms[i].sig);
    }
    free(syms);
}

/* Word at (line, col-bytes). Returns malloc'd word or NULL; also word start col and whether preceded by '.'. */
static char* lsp_word_at(const char* text, int want_line, int col, int* word_start_out, bool* member_out) {
    int line = 0;
    const char* p = text;
    while (line < want_line) {
        const char* nl = strchr(p, '\n');
        if (nl == NULL) return NULL;
        p = nl + 1;
        line++;
    }
    const char* line_end = strchr(p, '\n');
    int line_len = line_end ? (int)(line_end - p) : (int)strlen(p);
    if (col < 0) col = 0;
    if (col > line_len) col = line_len;
    int start = col;
    int end = col;
    while (start > 0 && lsp_is_word_char(p[start - 1])) start--;
    while (end < line_len && lsp_is_word_char(p[end])) end++;
    if (start == end) return NULL;
    *word_start_out = start;
    *member_out = start > 0 && p[start - 1] == '.';
    char* word = (char*)malloc((size_t)(end - start) + 1);
    memcpy(word, p + start, (size_t)(end - start));
    word[end - start] = '\0';
    return word;
}

typedef struct {
    const char* name;
    const char* sig;
    const char* doc;
} LspBuiltin;

static const LspBuiltin lsp_builtins[] = {
    {"say", "say(...values)", "Print values to standard output."},
    {"ask", "ask([prompt])", "Read one line of input and return it (typed)."},
    {"len", "len(value)", "Length of a string, list, dict or set (code points for strings)."},
    {"type", "type(value)", "Return the type name of a value."},
    {"str", "str(value)", "Convert a value to its string representation."},
    {"number", "number(value)", "Convert a string to a number."},
    {"int", "int(value)", "Convert a value to an integer."},
    {"append", "append(list, value)", "Append a value to a list."},
    {"sort", "sort(list)", "Sort a list of numbers in place."},
    {"sort_by", "sort_by(list, keyfunc)", "Return a new list sorted by keyfunc(item)."},
    {"map_list", "map_list(list, func)", "Return a new list with func applied to each item."},
    {"filter_list", "filter_list(list, func)", "Return items where func(item) is truthy."},
    {"reduce_list", "reduce_list(list, func, initial)", "Fold a list with func(acc, item)."},
    {"min_by", "min_by(list, keyfunc)", "Item with the smallest keyfunc value."},
    {"max_by", "max_by(list, keyfunc)", "Item with the largest keyfunc value."},
    {"find_index", "find_index(list, func)", "First index where func(item) is truthy, or -1."},
    {"any_match", "any_match(list, func)", "True if func is truthy for any item."},
    {"all_match", "all_match(list, func)", "True if func is truthy for all items."},
    {"http_request", "http_request(url[, body])", "HTTP(S) request; returns [status, body]."},
    {"http_server", "http_server(port[, handler])", "Create an HTTP server object."},
    {"read_file", "read_file(path)", "Read a whole file as a string."},
    {"write_file", "write_file(path, content)", "Write a string to a file."},
    {"file_exists", "file_exists(path)", "True if the file exists."},
    {"list_dir", "list_dir(path)", "Sorted list of names in a directory."},
    {"thread_spawn", "thread_spawn(func[, args...])", "Run a function on a new thread; returns a thread id."},
    {"thread_join", "thread_join(id)", "Wait for a thread and return its result."},
    {"atomic_new", "atomic_new(initial)", "Create a shared atomic integer cell."},
    {"atomic_inc", "atomic_inc(id)", "Atomically increment; returns the new value."},
    {"atomic_get", "atomic_get(id)", "Read an atomic cell."},
    {"typed_list", "typed_list(elem_type)", "Create an element-type-checked list."},
    {"typed_append", "typed_append(list, value)", "Append with element type checking."},
    {"typed_dict", "typed_dict(elem_type)", "Create an element-type-checked dict."},
    {"typed_set", "typed_set(elem_type)", "Create an element-type-checked set."},
    {"regex_search", "regex_search(pattern, text[, flags])", "True if the pattern matches anywhere in text."},
    {"regex_match", "regex_match(pattern, text[, flags])", "True if the pattern matches the whole text."},
    {"regex_find", "regex_find(pattern, text[, flags])", "First match text, or void."},
    {"regex_replace", "regex_replace(text, pattern, replacement[, flags])", "Replace matches; $0-$9 are groups."},
    {"error_new", "error_new(type, message)", "Create a typed error dict to throw."},
    {"error_type", "error_type(err)", "Type name of a typed or plain error."},
    {"error_message", "error_message(err)", "Message of a typed or plain error."},
    {"ffi_load", "ffi_load(path)", "Load a shared library (native only)."},
    {"ffi_call_i", "ffi_call_i(func_id[, args...])", "Call a C function returning an integer."},
    {"time_ms", "time_ms()", "Current epoch time in milliseconds (exact int64)."},
    {"clock_ms", "clock_ms()", "Monotonic clock in milliseconds."},
    {"sleep", "sleep(seconds)", "Sleep; releases the VM lock so threads can run."},
    {"json_parse", "json_parse(text)", "Parse JSON text into JTS values."},
    {"json_stringify", "json_stringify(value)", "Serialize a value to JSON text."},
    {"tensor", "tensor(list)", "Create a tensor from a flat list."},
    {"sigmoid", "sigmoid(x)", "Sigmoid activation."},
    {"relu", "relu(x)", "ReLU activation."},
    {"mse", "mse(predictions, actuals)", "Mean squared error."},
    {NULL, NULL, NULL}
};

static const char* lsp_keywords[] = {
    "say", "func", "if", "else", "elif", "while", "for", "end", "return",
    "class", "namespace", "abstract", "virtual", "override", "private",
    "protected", "public", "try", "catch", "finally", "throw", "defer",
    "new", "extends", "super", "self", "true", "false", "void", "bring",
    "del", "assert", "and", "or", "not", "in", "of", "to", "is", "yield",
    "ask", "len", "type", NULL
};

static const char* lsp_method_names[] = {
    "upper", "lower", "trim", "split", "contains", "replace", "substring",
    "starts_with", "ends_with", "length", "append", "pop", "sort", "reverse",
    "index", "keys", "values", "items", "get", "has", "update", "add",
    "remove", "clear", "copy", "extend", "insert", "find", "count",
    "capitalize", "title", "swapcase", "is_digit", "is_alpha", "is_alnum",
    "is_space", "is_upper", "is_lower", "zfill", "ljust", "rjust", "center",
    "join", "lstrip", "rstrip", "splitlines", "format", "_add", "_sub",
    "_mul", "_div", "_mod", "_neg", "_eq", "_lt", "_str", "init", "destroy",
    NULL
};

static void lsp_respond(StrBuf* result_sb, const char* id_raw) {
    StrBuf out;
    sb_init(&out);
    sb_puts(&out, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_puts(&out, id_raw);
    sb_puts(&out, ",\"result\":");
    sb_puts(&out, result_sb->buf ? result_sb->buf : "null");
    sb_putc(&out, '}');
    lsp_send(out.buf);
    sb_free(&out);
}

static void lsp_respond_error(const char* id_raw, int code, const char* message) {
    StrBuf out;
    sb_init(&out);
    sb_puts(&out, "{\"jsonrpc\":\"2.0\",\"id\":");
    sb_puts(&out, id_raw);
    sb_printf(&out, ",\"error\":{\"code\":%d,\"message\":", code);
    sb_put_json_escaped(&out, message, (int)strlen(message));
    sb_puts(&out, "}}");
    lsp_send(out.buf);
    sb_free(&out);
}

static void lsp_add_item(StrBuf* sb, bool* first, const char* label, int kind, const char* detail) {
    if (!*first) sb_putc(sb, ',');
    *first = false;
    sb_puts(sb, "{\"label\":");
    sb_put_json_escaped(sb, label, (int)strlen(label));
    sb_printf(sb, ",\"kind\":%d", kind);
    if (detail != NULL) {
        sb_puts(sb, ",\"detail\":");
        sb_put_json_escaped(sb, detail, (int)strlen(detail));
    }
    sb_putc(sb, '}');
}

static bool lsp_parse_position(const char* payload, int len, int* line_out, int* char_out) {
    int ppos = json_find_key(payload, len, "position", 0, false);
    if (ppos < 0) return false;
    if (!json_get_int_field_after(payload, len, "line", ppos, line_out)) return false;
    if (!json_get_int_field_after(payload, len, "character", ppos, char_out)) return false;
    return true;
}

static int jts_lsp(void) {
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    bool shutdown_received = false;
    char header[1024];
    for (;;) {
        int content_length = 0;
        bool any_header = false;
        while (fgets(header, sizeof(header), stdin) != NULL) {
            any_header = true;
            if (strcmp(header, "\r\n") == 0 || strcmp(header, "\n") == 0) break;
            if (strlen(header) >= 15) {
                char low[16];
                for (int i = 0; i < 15; i++) low[i] = (char)(header[i] >= 'A' && header[i] <= 'Z' ? header[i] + 32 : header[i]);
                low[15] = '\0';
                if (memcmp(low, "content-length:", 15) == 0) content_length = atoi(header + 15);
            }
        }
        if (!any_header || content_length <= 0) break;
        char* payload = (char*)malloc((size_t)content_length + 1);
        if (payload == NULL) break;
        size_t read_total = 0;
        while (read_total < (size_t)content_length) {
            size_t got = fread(payload + read_total, 1, (size_t)content_length - read_total, stdin);
            if (got == 0) break;
            read_total += got;
        }
        payload[read_total] = '\0';
        int plen = (int)read_total;

        char* method = json_get_string_field(payload, plen, "method", 0, false);
        char* id_raw = json_get_id_raw(payload, plen);
        bool is_request = id_raw != NULL;
        int action = 0; /* 1 = exit loop */
        if (method != NULL) {
            if (strcmp(method, "initialize") == 0) {
                StrBuf res; sb_init(&res);
                sb_puts(&res, "{\"capabilities\":{\"textDocumentSync\":1,\"completionProvider\":{\"triggerCharacters\":[\".\"]},\"hoverProvider\":true,\"definitionProvider\":true},\"serverInfo\":{\"name\":\"jts-lsp\",\"version\":\"0.1.0\"}}");
                if (is_request) lsp_respond(&res, id_raw);
                sb_free(&res);
            } else if (strcmp(method, "shutdown") == 0) {
                shutdown_received = true;
                if (is_request) {
                    StrBuf res; sb_init(&res); sb_puts(&res, "null");
                    lsp_respond(&res, id_raw);
                    sb_free(&res);
                }
            } else if (strcmp(method, "exit") == 0) {
                action = 1;
            } else if (strcmp(method, "initialized") == 0) {
                /* notification: nothing to do */
            } else if (strcmp(method, "textDocument/didOpen") == 0 ||
                       strcmp(method, "textDocument/didChange") == 0) {
                char* uri = json_get_string_field(payload, plen, "uri", 0, false);
                char* text = json_get_string_field(payload, plen, "text", 0, true);
                if (uri != NULL && text != NULL) {
                    lsp_set_doc(uri, text);
                    lsp_publish_diagnostics(uri, text);
                }
                free(uri);
                free(text);
            } else if (strcmp(method, "textDocument/didClose") == 0) {
                char* uri = json_get_string_field(payload, plen, "uri", 0, false);
                if (uri != NULL) {
                    lsp_publish_diagnostics(uri, NULL);
                    lsp_remove_doc(uri);
                }
                free(uri);
            } else if (strcmp(method, "textDocument/completion") == 0) {
                StrBuf res; sb_init(&res);
                sb_putc(&res, '[');
                char* uri = json_get_string_field(payload, plen, "uri", 0, false);
                int pline = 0, pchar = 0;
                bool first = true;
                LspDoc* doc = uri != NULL ? lsp_find_doc(uri) : NULL;
                if (doc != NULL && lsp_parse_position(payload, plen, &pline, &pchar)) {
                    int wstart = 0;
                    bool is_member = false;
                    char* word = lsp_word_at(doc->text, pline, pchar, &wstart, &is_member);
                    if (!is_member) {
                        const char* lp = doc->text;
                        for (int li = 0; li < pline; li++) {
                            const char* nl = strchr(lp, '\n');
                            if (nl == NULL) { lp = NULL; break; }
                            lp = nl + 1;
                        }
                        if (lp != NULL && pchar > 0 && lp[pchar - 1] == '.') is_member = true;
                    }
                    /* prefix = word portion before cursor */
                    int prefix_len = 0;
                    if (word != NULL) {
                        int wlen = (int)strlen(word);
                        int used = pchar - wstart;
                        if (used < 0) used = 0;
                        if (used > wlen) used = wlen;
                        prefix_len = used;
                    }
                    if (is_member) {
                        for (int i = 0; lsp_method_names[i] != NULL; i++) {
                            if (prefix_len == 0 || strncmp(lsp_method_names[i], word, (size_t)prefix_len) == 0) {
                                if (word == NULL || strncmp(lsp_method_names[i], word, (size_t)prefix_len) == 0)
                                    lsp_add_item(&res, &first, lsp_method_names[i], 2, "method");
                            }
                        }
                    } else {
                        for (int i = 0; lsp_keywords[i] != NULL; i++) {
                            if (word == NULL || strncmp(lsp_keywords[i], word, (size_t)prefix_len) == 0)
                                lsp_add_item(&res, &first, lsp_keywords[i], 14, "keyword");
                        }
                        for (int i = 0; lsp_builtins[i].name != NULL; i++) {
                            bool dup_kw = false;
                            for (int k = 0; lsp_keywords[k] != NULL; k++) {
                                if (strcmp(lsp_keywords[k], lsp_builtins[i].name) == 0) { dup_kw = true; break; }
                            }
                            if (dup_kw) continue;
                            if (word == NULL || strncmp(lsp_builtins[i].name, word, (size_t)prefix_len) == 0)
                                lsp_add_item(&res, &first, lsp_builtins[i].name, 3, lsp_builtins[i].sig);
                        }
                        LspSymbol* syms = NULL;
                        int scount = lsp_collect_symbols(doc->text, &syms);
                        for (int i = 0; i < scount; i++) {
                            if (word == NULL || strncmp(syms[i].name, word, (size_t)prefix_len) == 0)
                                lsp_add_item(&res, &first, syms[i].name, syms[i].kind, syms[i].sig);
                        }
                        lsp_free_symbols(syms, scount);
                    }
                    free(word);
                }
                sb_putc(&res, ']');
                if (is_request) lsp_respond(&res, id_raw);
                sb_free(&res);
                free(uri);
            } else if (strcmp(method, "textDocument/hover") == 0) {
                StrBuf res; sb_init(&res);
                sb_puts(&res, "null");
                char* uri = json_get_string_field(payload, plen, "uri", 0, false);
                int pline = 0, pchar = 0;
                LspDoc* doc = uri != NULL ? lsp_find_doc(uri) : NULL;
                if (doc != NULL && lsp_parse_position(payload, plen, &pline, &pchar)) {
                    int wstart = 0;
                    bool is_member = false;
                    char* word = lsp_word_at(doc->text, pline, pchar, &wstart, &is_member);
                    if (word != NULL) {
                        char* hover_text = NULL;
                        bool hover_owned = false;
                        LspSymbol* syms = NULL;
                        int scount = lsp_collect_symbols(doc->text, &syms);
                        for (int i = 0; i < scount; i++) {
                            if (strcmp(syms[i].name, word) == 0) {
                                hover_text = syms[i].sig;
                                break;
                            }
                        }
                        if (hover_text == NULL) {
                            for (int i = 0; lsp_builtins[i].name != NULL; i++) {
                                if (strcmp(lsp_builtins[i].name, word) == 0) {
                                    StrBuf hb; sb_init(&hb);
                                    sb_printf(&hb, "```jts\n%s\n```\n%s", lsp_builtins[i].sig, lsp_builtins[i].doc);
                                    hover_text = hb.buf;
                                    /* hb.buf ownership moved to hover_text handling below via copy */
                                    StrBuf copy; sb_init(&copy); sb_puts(&copy, hover_text);
                                    hover_text = copy.buf;
                                    hover_owned = true;
                                    sb_free(&hb);
                                    break;
                                }
                            }
                        }
                        if (hover_text != NULL) {
                            sb_free(&res);
                            sb_init(&res);
                            sb_puts(&res, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
                            sb_put_json_escaped(&res, hover_text, (int)strlen(hover_text));
                            sb_printf(&res, "},\"range\":{\"start\":{\"line\":%d,\"character\":%d},\"end\":{\"line\":%d,\"character\":%d}}}",
                                      pline, wstart, pline, wstart + (int)strlen(word));
                        }
                        if (hover_owned) free(hover_text);
                        lsp_free_symbols(syms, scount);
                        free(word);
                    }
                }
                if (is_request) lsp_respond(&res, id_raw);
                sb_free(&res);
                free(uri);
            } else if (strcmp(method, "textDocument/definition") == 0) {
                StrBuf res; sb_init(&res);
                sb_puts(&res, "null");
                char* uri = json_get_string_field(payload, plen, "uri", 0, false);
                int pline = 0, pchar = 0;
                LspDoc* doc = uri != NULL ? lsp_find_doc(uri) : NULL;
                if (doc != NULL && lsp_parse_position(payload, plen, &pline, &pchar)) {
                    int wstart = 0;
                    bool is_member = false;
                    char* word = lsp_word_at(doc->text, pline, pchar, &wstart, &is_member);
                    if (word != NULL && !is_member) {
                        LspSymbol* syms = NULL;
                        int scount = lsp_collect_symbols(doc->text, &syms);
                        for (int i = 0; i < scount; i++) {
                            if (strcmp(syms[i].name, word) == 0) {
                                sb_free(&res);
                                sb_init(&res);
                                sb_puts(&res, "{\"uri\":");
                                sb_put_json_escaped(&res, uri, (int)strlen(uri));
                                sb_printf(&res, ",\"range\":{\"start\":{\"line\":%d,\"character\":0},\"end\":{\"line\":%d,\"character\":%d}}}",
                                          syms[i].line, syms[i].line, (int)strlen(syms[i].sig));
                                break;
                            }
                        }
                        lsp_free_symbols(syms, scount);
                    }
                    free(word);
                }
                if (is_request) lsp_respond(&res, id_raw);
                sb_free(&res);
                free(uri);
            } else if (is_request) {
                StrBuf emsg; sb_init(&emsg);
                sb_printf(&emsg, "Method not found: %s", method);
                lsp_respond_error(id_raw, -32601, emsg.buf ? emsg.buf : "Method not found");
                sb_free(&emsg);
            }
        }
        free(method);
        free(id_raw);
        free(payload);
        if (action == 1) break;
    }
    return shutdown_received ? 0 : 1;
}

static int cmp_test_names(const void* a, const void* b) {
    return strcmp(*(char* const*)a, *(char* const*)b);
}

static int run_tests(const char* dir) {
    char** names = NULL;
    int count = 0, capacity = 0;
#ifdef _WIN32
    {
        char pattern[1100];
        size_t dlen = strlen(dir);
        if (dlen > 0 && (dir[dlen - 1] == '\\' || dir[dlen - 1] == '/'))
            snprintf(pattern, sizeof(pattern), "%s*.jts", dir);
        else
            snprintf(pattern, sizeof(pattern), "%s\\*.jts", dir);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h == INVALID_HANDLE_VALUE) {
            fprintf(stderr, "No test files found in '%s'\n", dir);
            return 74;
        }
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
            if (count == capacity) { capacity = capacity < 16 ? 16 : capacity * 2; names = (char**)realloc(names, sizeof(char*) * (size_t)capacity); }
            size_t nl = strlen(fd.cFileName) + 1;
            names[count] = (char*)malloc(nl); memcpy(names[count], fd.cFileName, nl); count++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    {
        DIR* d = opendir(dir);
        if (d == NULL) {
            fprintf(stderr, "Cannot open test directory '%s'\n", dir);
            return 74;
        }
        struct dirent* ent;
        while ((ent = readdir(d)) != NULL) {
            size_t nl = strlen(ent->d_name);
            if (nl <= 4 || strcmp(ent->d_name + nl - 4, ".jts") != 0) continue;
            if (count == capacity) { capacity = capacity < 16 ? 16 : capacity * 2; names = (char**)realloc(names, sizeof(char*) * (size_t)capacity); }
            names[count] = (char*)malloc(nl + 1); memcpy(names[count], ent->d_name, nl + 1); count++;
        }
        closedir(d);
    }
#endif
    if (count > 1) qsort(names, (size_t)count, sizeof(char*), cmp_test_names);

    int passed = 0, failed = 0, skipped = 0;
    for (int i = 0; i < count; i++) {
        const char* name = names[i];
        if (strcmp(name, "http_server.jts") == 0 || strcmp(name, "web_test.jts") == 0 ||
            strcmp(name, "website.jts") == 0) {
            printf("SKIP %s (long-running server test)\n", name);
            skipped++;
            continue;
        }
        char path[1100];
        size_t dlen = strlen(dir);
        if (dlen > 0 && (dir[dlen - 1] == '\\' || dir[dlen - 1] == '/'))
            snprintf(path, sizeof(path), "%s%s", dir, name);
        else
            snprintf(path, sizeof(path), "%s/%s", dir, name);
        printf("RUN %s ... ", name);
        fflush(stdout);
        char* source = read_file(path);
        set_script_program_dir(path);
        init_vm();
        InterpretResult r = interpret(source);
        free_vm();
        free_file(source);
        if (r == INTERPRET_OK) {
            printf("PASS\n");
            passed++;
        } else {
            printf("FAIL (exit %d)\n", r == INTERPRET_COMPILE_ERROR ? 65 : 70);
            failed++;
        }
        fflush(stdout);
    }
    printf("\n%d passed, %d failed, %d skipped (of %d files)\n", passed, failed, skipped, count);
    for (int i = 0; i < count; i++) free(names[i]);
    free(names);
    return failed > 0 ? 1 : 0;
}

static void chunk_set_breakpoint_at_line_recursive(Chunk* chunk, int line_num) {
    for (int i = 0; i < chunk->count; i++) {
        if (chunk->lines[i] == line_num) {
            chunk_set_breakpoint(chunk, i, true);
        }
    }
    for (int i = 0; i < chunk->constants.count; i++) {
        Value val = chunk->constants.values[i];
        if (IS_OBJ(val) && AS_OBJ(val)->type == OBJ_FUNCTION) {
            ObjFunction* func = AS_FUNCTION(val);
            chunk_set_breakpoint_at_line_recursive(&func->chunk, line_num);
        }
    }
}

static void debug_run_file(const char* path) {
    char* source = read_file(path);
    if (source == NULL) {
        fprintf(stderr, "Could not read file '%s'\n", path);
        exit(65);
    }

    init_vm();
    vm_set_debug_enabled(true);

    Chunk chunk;
    init_chunk(&chunk);

    if (!compile(source, &chunk)) {
        fprintf(stderr, "{\"event\":\"error\",\"message\":\"Compilation failed\"}\n");
        free_chunk(&chunk);
        free_vm();
        free_file(source);
        exit(65);
    }

    chunk_store_source(&chunk, source, (int)strlen(source));

    ObjFunction* function = new_function();
    function->chunk = chunk;

    push(OBJ_VAL(function));
    vm_call(OBJ_VAL(function), 0);

    fprintf(stderr, "{\"event\":\"started\"}\n");
    fflush(stderr);

    char line[4096];
    for (;;) {
        if (fgets(line, sizeof(line), stdin) == NULL) break;

        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0) continue;

        bool did_run = false;
        if (strstr(line, "\"command\":\"continue\"")) {
            vm_debug_continue();
            did_run = true;
        } else if (strstr(line, "\"command\":\"stepIn\"")) {
            vm_debug_step_in();
            did_run = true;
        } else if (strstr(line, "\"command\":\"stepOver\"")) {
            vm_debug_step_over();
            did_run = true;
        } else if (strstr(line, "\"command\":\"stepOut\"")) {
            vm_debug_step_out();
            did_run = true;
        } else if (strstr(line, "\"command\":\"setBreakpoints\"")) {
            chunk_clear_all_breakpoints(&chunk);
            for (int i = 0; i < chunk.constants.count; i++) {
                Value val = chunk.constants.values[i];
                if (IS_OBJ(val) && AS_OBJ(val)->type == OBJ_FUNCTION) {
                    ObjFunction* func = AS_FUNCTION(val);
                    chunk_clear_all_breakpoints(&func->chunk);
                }
            }

            const char* bp = strstr(line, "\"lines\":");
            if (bp) {
                bp += 8;
                while (*bp) {
                    while (*bp && (*bp < '0' || *bp > '9')) bp++;
                    if (!*bp) break;
                    int line_num = atoi(bp);
                    chunk_set_breakpoint_at_line_recursive(&chunk, line_num);
                    while (*bp && *bp >= '0' && *bp <= '9') bp++;
                }
            }
            printf("{\"event\":\"breakpointsSet\"}\n");
            fflush(stdout);
        } else if (strstr(line, "\"command\":\"scopes\"")) {
            int frame_count;
            const char* names[64];
            int lines[64];
            vm_get_stack_frame_names(names, lines, &frame_count);

            printf("{\"event\":\"scopes\",\"frames\":[");
            for (int i = 0; i < frame_count; i++) {
                if (i > 0) printf(",");
                printf("{\"name\":\"%s\",\"line\":%d}", names[i], lines[i]);
            }
            printf("]}\n");
            fflush(stdout);
        } else if (strstr(line, "\"command\":\"variables\"")) {
            const char* frame_str = strstr(line, "\"frame\":");
            int frame_idx = 0;
            if (frame_str) {
                frame_idx = atoi(frame_str + 8);
            }

            const char* vnames[256];
            int vlengths[256];
            Value vvalues[256];
            int vcount = 0;
            vm_get_variables(frame_idx, vnames, vlengths, vvalues, &vcount);

            printf("{\"event\":\"variables\",\"variables\":[");
            for (int i = 0; i < vcount; i++) {
                if (i > 0) printf(",");
                printf("{\"name\":\"%.*s\",\"value\":\"", vlengths[i], vnames[i]);
                print_value(vvalues[i]);
                printf("\"}");
            }
            printf("]}\n");
            fflush(stdout);
        } else if (strstr(line, "\"command\":\"globals\"")) {
            const char* gnames[256];
            Value gvalues[256];
            int gcount = 0;
            int gtotal = 256;
            vm_get_globals(gnames, gvalues, &gcount, &gtotal);

            printf("{\"event\":\"globals\",\"variables\":[");
            for (int i = 0; i < gcount; i++) {
                if (i > 0) printf(",");
                printf("{\"name\":\"%s\",\"value\":\"", gnames[i]);
                print_value(gvalues[i]);
                printf("\"}");
            }
            printf("]}\n");
            fflush(stdout);
        } else if (strstr(line, "\"command\":\"stop\"")) {
            break;
        }

        if (did_run) {
            InterpretResult result = vm_exec();
            if (vm_is_debug_paused()) {
                int line_num = vm_get_current_line();
                fprintf(stderr, "{\"event\":\"stopped\",\"reason\":\"%s\",\"line\":%d}\n",
                        vm_get_debug_stop_reason(), line_num);
                fflush(stderr);
            } else {
                /* Program ended */
                fprintf(stderr, "{\"event\":\"terminated\"}\n");
                fflush(stderr);
                break;
            }
        }
    }

    /* chunk ownership was transferred to the script function above;
       free_vm() releases it, so do not free_chunk(&chunk) here. */
    free_vm();
    free_file(source);
}

/* ---- Package manager (jts pkg): local scroll packages via jts.json ----
   Packages are installed into ./scrolls/<name>.jts (dotted names map to
   subdirectories), which is exactly where bring_scroll()/`bring` looks.
   The manifest records each package's source (local path or URL) so
   `pkg update` can refresh installs. Installs are compile-checked. */
#ifndef __EMSCRIPTEN__

typedef struct {
    char* name;
    char* source;
} PkgDep;

typedef struct {
    char* name;
    PkgDep* deps;
    int count;
    int capacity;
} PkgManifest;

static char* pkg_strdup(const char* s) {
    size_t n = strlen(s);
    char* p = (char*)malloc(n + 1);
    if (p != NULL) memcpy(p, s, n + 1);
    return p;
}

static bool pkg_valid_name(const char* name) {
    if (name == NULL) return false;
    size_t len = strlen(name);
    if (len == 0 || len > 100) return false;
    if (name[0] == '.' || name[len - 1] == '.') return false;
    if (strstr(name, "..") != NULL) return false;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

static bool pkg_is_url(const char* s) {
    return strncmp(s, "http://", 7) == 0 || strncmp(s, "https://", 8) == 0;
}

static bool pkg_url_safe(const char* url) {
    /* Rejected characters would break or inject into the system() shell
       command used for the curl download. */
    return strpbrk(url, "\"'`&|<>^% \t\r\n") == NULL;
}

static void pkg_rel_path(const char* name, char* out, size_t outsize) {
    size_t i = 0;
    for (const char* p = name; *p != '\0' && i + 1 < outsize; p++) {
        out[i++] = (*p == '.') ? '/' : *p;
    }
    out[i] = '\0';
}

static void pkg_dest_path(const char* name, char* out, size_t outsize) {
    char rel[256];
    pkg_rel_path(name, rel, sizeof(rel));
    snprintf(out, outsize, "scrolls/%s.jts", rel);
}

static void pkg_ensure_dir(const char* path) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char* p = buf + 1; *p != '\0'; p++) {
        if (*p == '/' || *p == '\\') {
            char sep = *p;
            *p = '\0';
#ifdef _WIN32
            _mkdir(buf);
#else
            mkdir(buf, 0777);
#endif
            *p = sep;
        }
    }
#ifdef _WIN32
    _mkdir(buf);
#else
    mkdir(buf, 0777);
#endif
}

static void pkg_ensure_parent_dirs(const char* path) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    char* slash = strrchr(buf, '/');
    char* bslash = strrchr(buf, '\\');
    char* last = slash > bslash ? slash : bslash;
    if (last != NULL) {
        *last = '\0';
        pkg_ensure_dir(buf);
    }
}

static char* pkg_read_text(const char* path) {
    FILE* f = fopen(path, "rb");
    if (f == NULL) return NULL;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) { fclose(f); return NULL; }
    char* buf = (char*)malloc((size_t)size + 1);
    if (buf == NULL) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)size, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static bool pkg_copy_file(const char* src, const char* dst) {
    FILE* in = fopen(src, "rb");
    if (in == NULL) return false;
    pkg_ensure_parent_dirs(dst);
    FILE* out = fopen(dst, "wb");
    if (out == NULL) { fclose(in); return false; }
    unsigned char buf[8192];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    fclose(in);
    if (fclose(out) != 0) ok = false;
    return ok;
}

static bool pkg_download(const char* url, const char* dst) {
    if (!pkg_url_safe(url)) {
        fprintf(stderr, "Error: URL contains characters that are not allowed: %s\n", url);
        return false;
    }
    pkg_ensure_parent_dirs(dst);
    char cmd[2048];
    snprintf(cmd, sizeof(cmd), "curl -fsSL \"%s\" -o \"%s\"", url, dst);
    int rc = system(cmd);
    if (rc != 0) {
        remove(dst);
        fprintf(stderr, "Error: download failed (curl exit %d): %s\n", rc, url);
        return false;
    }
    return true;
}

static bool pkg_check_compiles(const char* path) {
    char* source = pkg_read_text(path);
    if (source == NULL) return false;
    init_vm();
    Chunk chunk;
    init_chunk(&chunk);
    bool ok = compile(source, &chunk);
    free_chunk(&chunk);
    free_vm();
    free(source);
    return ok;
}

static void pkg_manifest_free(PkgManifest* m) {
    free(m->name);
    for (int i = 0; i < m->count; i++) {
        free(m->deps[i].name);
        free(m->deps[i].source);
    }
    free(m->deps);
    m->name = NULL;
    m->deps = NULL;
    m->count = 0;
    m->capacity = 0;
}

static void pkg_manifest_add(PkgManifest* m, const char* name, const char* source) {
    if (m->count == m->capacity) {
        int ncap = m->capacity == 0 ? 8 : m->capacity * 2;
        m->deps = (PkgDep*)realloc(m->deps, sizeof(PkgDep) * (size_t)ncap);
        m->capacity = ncap;
    }
    m->deps[m->count].name = pkg_strdup(name);
    m->deps[m->count].source = pkg_strdup(source);
    m->count++;
}

static int pkg_manifest_find(PkgManifest* m, const char* name) {
    for (int i = 0; i < m->count; i++) {
        if (strcmp(m->deps[i].name, name) == 0) return i;
    }
    return -1;
}

static void pkg_default_name(char* out, size_t outsize) {
    char cwd[1024];
    if (_getcwd(cwd, sizeof(cwd)) == NULL) {
        snprintf(out, outsize, "app");
        return;
    }
    char* slash = strrchr(cwd, '\\');
    char* fslash = strrchr(cwd, '/');
    char* last = slash > fslash ? slash : fslash;
    const char* base = last != NULL ? last + 1 : cwd;
    if (base[0] == '\0') base = "app";
    snprintf(out, outsize, "%s", base);
}

/* Parse one JSON string at *cursor (pointing at '"'). Returns malloc'd
   unescaped value and advances *cursor past the closing quote, or NULL. */
static char* pkg_parse_json_string(const char** cursor) {
    const char* p = *cursor;
    if (*p != '"') return NULL;
    p++;
    size_t cap = 64, len = 0;
    char* out = (char*)malloc(cap);
    if (out == NULL) return NULL;
    while (*p != '\0' && *p != '"') {
        char c = *p++;
        if (c == '\\' && *p != '\0') {
            char e = *p++;
            c = (e == 'n') ? '\n' : (e == 't') ? '\t' : (e == 'r') ? '\r' : e;
        }
        if (len + 2 > cap) {
            cap *= 2;
            out = (char*)realloc(out, cap);
        }
        out[len++] = c;
    }
    if (*p == '"') p++;
    out[len] = '\0';
    *cursor = p;
    return out;
}

static const char* pkg_skip_ws(const char* p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static bool pkg_load_manifest(PkgManifest* m) {
    m->name = NULL;
    m->deps = NULL;
    m->count = 0;
    m->capacity = 0;
    char* text = pkg_read_text("jts.json");
    if (text == NULL) {
        char def[256];
        pkg_default_name(def, sizeof(def));
        m->name = pkg_strdup(def);
        return false;
    }
    const char* p = text;
    const char* name_key = strstr(p, "\"name\"");
    if (name_key != NULL) {
        const char* q = pkg_skip_ws(name_key + 6);
        if (*q == ':') {
            q = pkg_skip_ws(q + 1);
            m->name = pkg_parse_json_string(&q);
        }
    }
    if (m->name == NULL) m->name = pkg_strdup("app");
    const char* deps_key = strstr(p, "\"dependencies\"");
    if (deps_key != NULL) {
        const char* q = strchr(deps_key, '{');
        if (q != NULL) {
            q++;
            for (;;) {
                q = pkg_skip_ws(q);
                if (*q == ',' ) { q++; continue; }
                if (*q == '}' || *q == '\0') break;
                char* dep_name = pkg_parse_json_string(&q);
                if (dep_name == NULL) break;
                q = pkg_skip_ws(q);
                if (*q != ':') { free(dep_name); break; }
                q = pkg_skip_ws(q + 1);
                char* dep_source = pkg_parse_json_string(&q);
                if (dep_source == NULL) { free(dep_name); break; }
                pkg_manifest_add(m, dep_name, dep_source);
                free(dep_name);
                free(dep_source);
            }
        }
    }
    free(text);
    return true;
}

static void pkg_sb_put_json_string(StrBuf* sb, const char* s) {
    sb_printf(sb, "\"");
    for (const char* p = s; *p != '\0'; p++) {
        if (*p == '"' || *p == '\\') sb_printf(sb, "\\%c", *p);
        else if (*p == '\n') sb_puts(sb, "\\n");
        else if (*p == '\t') sb_puts(sb, "\\t");
        else if (*p == '\r') sb_puts(sb, "\\r");
        else sb_printf(sb, "%c", *p);
    }
    sb_printf(sb, "\"");
}

static bool pkg_save_manifest(PkgManifest* m) {
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, "{\n  \"name\": ");
    pkg_sb_put_json_string(&sb, m->name != NULL ? m->name : "app");
    sb_puts(&sb, ",\n  \"version\": \"1.0.0\",\n  \"dependencies\": {");
    for (int i = 0; i < m->count; i++) {
        if (i > 0) sb_puts(&sb, ",");
        sb_puts(&sb, "\n    ");
        pkg_sb_put_json_string(&sb, m->deps[i].name);
        sb_puts(&sb, ": ");
        pkg_sb_put_json_string(&sb, m->deps[i].source);
    }
    if (m->count > 0) sb_puts(&sb, "\n  ");
    sb_puts(&sb, "}\n}\n");
    FILE* f = fopen("jts.json", "w");
    if (f == NULL) { sb_free(&sb); return false; }
    fputs(sb.buf, f);
    bool ok = fclose(f) == 0;
    sb_free(&sb);
    return ok;
}

static bool pkg_install_source(const char* name, const char* source, char* dest_out, size_t dest_size) {
    pkg_dest_path(name, dest_out, dest_size);
    bool ok;
    if (pkg_is_url(source)) {
        ok = pkg_download(source, dest_out);
    } else {
        ok = pkg_copy_file(source, dest_out);
    }
    if (!ok) return false;
    if (!pkg_check_compiles(dest_out)) {
        fprintf(stderr, "Error: '%s' does not compile; package not installed.\n", dest_out);
        remove(dest_out);
        return false;
    }
    return true;
}

static void pkg_print_usage(void) {
    printf("Usage:\n");
    printf("  jts pkg init [name]                  Create jts.json + scrolls/ directory\n");
    printf("  jts pkg add <name> <source>          Install a package (local path or URL) into scrolls/\n");
    printf("  jts pkg add <url-or-name>            Install from URL or ./<name>.jts / ./vendor/<name>.jts\n");
    printf("  jts pkg list                         List manifest dependencies and installed scrolls\n");
    printf("  jts pkg remove <name>                Remove an installed package\n");
    printf("  jts pkg update [name]                Refresh package(s) from their recorded sources\n");
}

static int jts_pkg_command(int argc, const char* argv[], int start) {
    if (start >= argc || strcmp(argv[start], "--help") == 0 || strcmp(argv[start], "-h") == 0 || strcmp(argv[start], "help") == 0) {
        pkg_print_usage();
        return start >= argc ? 1 : 0;
    }
    const char* sub = argv[start];

    if (strcmp(sub, "init") == 0) {
        FILE* existing = fopen("jts.json", "rb");
        if (existing != NULL) {
            fclose(existing);
            fprintf(stderr, "Error: 'jts.json' already exists in this folder.\n");
            return 1;
        }
        PkgManifest m;
        pkg_load_manifest(&m);
        if (start + 1 < argc) {
            if (!pkg_valid_name(argv[start + 1])) {
                fprintf(stderr, "Error: invalid project name '%s'\n", argv[start + 1]);
                pkg_manifest_free(&m);
                return 1;
            }
            free(m.name);
            m.name = pkg_strdup(argv[start + 1]);
        }
        pkg_ensure_dir("scrolls");
        if (!pkg_save_manifest(&m)) {
            fprintf(stderr, "Error: cannot write 'jts.json'\n");
            pkg_manifest_free(&m);
            return 1;
        }
        printf("Created: jts.json\n");
        printf("Created: scrolls/\n");
        printf("Add packages with: jts pkg add <name> <source>\n");
        pkg_manifest_free(&m);
        return 0;
    }

    if (strcmp(sub, "add") == 0) {
        const char* name = NULL;
        const char* source = NULL;
        char name_buf[256];
        char url_name[256];
        if (start + 2 < argc) {
            name = argv[start + 1];
            source = argv[start + 2];
        } else if (start + 1 < argc) {
            const char* arg = argv[start + 1];
            if (pkg_is_url(arg)) {
                const char* base = strrchr(arg, '/');
                base = base != NULL ? base + 1 : arg;
                snprintf(url_name, sizeof(url_name), "%s", base);
                char* q = strpbrk(url_name, "?#");
                if (q != NULL) *q = '\0';
                size_t blen = strlen(url_name);
                if (blen > 4 && strcmp(url_name + blen - 4, ".jts") == 0) url_name[blen - 4] = '\0';
                name = url_name;
                source = arg;
            } else {
                name = arg;
                char rel[256];
                pkg_rel_path(arg, rel, sizeof(rel));
                char candidate[512];
                char* candidates[3];
                snprintf(candidate, sizeof(candidate), "./%s.jts", rel);
                candidates[0] = pkg_strdup(candidate);
                snprintf(candidate, sizeof(candidate), "./vendor/%s.jts", rel);
                candidates[1] = pkg_strdup(candidate);
                snprintf(candidate, sizeof(candidate), "./scrolls-src/%s.jts", rel);
                candidates[2] = pkg_strdup(candidate);
                source = NULL;
                for (int i = 0; i < 3; i++) {
                    FILE* cf = fopen(candidates[i], "rb");
                    if (cf != NULL) {
                        fclose(cf);
                        source = candidates[i];
                        break;
                    }
                }
                if (source == NULL) {
                    fprintf(stderr, "Error: cannot find a local source for '%s'\n", arg);
                    fprintf(stderr, "Tried: ./%s.jts, ./vendor/%s.jts, ./scrolls-src/%s.jts\n", rel, rel, rel);
                    fprintf(stderr, "Or pass an explicit source: jts pkg add %s <path-or-url>\n", arg);
                    for (int i = 0; i < 3; i++) free(candidates[i]);
                    return 1;
                }
                snprintf(name_buf, sizeof(name_buf), "%s", source);
                name = arg;
                (void)name_buf;
                PkgManifest pre_m;
                bool had_manifest = pkg_load_manifest(&pre_m);
                pkg_manifest_free(&pre_m);
                (void)had_manifest;
                char dest[512];
                if (!pkg_valid_name(name)) {
                    fprintf(stderr, "Error: invalid package name '%s'\n", name);
                    for (int i = 0; i < 3; i++) free(candidates[i]);
                    return 1;
                }
                if (!pkg_install_source(name, source, dest, sizeof(dest))) {
                    for (int i = 0; i < 3; i++) free(candidates[i]);
                    return 1;
                }
                PkgManifest m;
                pkg_load_manifest(&m);
                int idx = pkg_manifest_find(&m, name);
                if (idx >= 0) {
                    free(m.deps[idx].source);
                    m.deps[idx].source = pkg_strdup(source);
                } else {
                    pkg_manifest_add(&m, name, source);
                }
                if (!pkg_save_manifest(&m)) {
                    fprintf(stderr, "Error: cannot write 'jts.json'\n");
                    pkg_manifest_free(&m);
                    for (int i = 0; i < 3; i++) free(candidates[i]);
                    return 1;
                }
                printf("Added %s -> %s\n", name, dest);
                pkg_manifest_free(&m);
                for (int i = 0; i < 3; i++) free(candidates[i]);
                return 0;
            }
        } else {
            fprintf(stderr, "Usage: jts pkg add <name> <source>\n");
            return 1;
        }
        if (!pkg_valid_name(name)) {
            fprintf(stderr, "Error: invalid package name '%s'\n", name);
            return 1;
        }
        char dest[512];
        if (!pkg_install_source(name, source, dest, sizeof(dest))) return 1;
        PkgManifest m;
        pkg_load_manifest(&m);
        int idx = pkg_manifest_find(&m, name);
        if (idx >= 0) {
            free(m.deps[idx].source);
            m.deps[idx].source = pkg_strdup(source);
        } else {
            pkg_manifest_add(&m, name, source);
        }
        if (!pkg_save_manifest(&m)) {
            fprintf(stderr, "Error: cannot write 'jts.json'\n");
            pkg_manifest_free(&m);
            return 1;
        }
        printf("Added %s -> %s\n", name, dest);
        pkg_manifest_free(&m);
        return 0;
    }

    if (strcmp(sub, "list") == 0) {
        PkgManifest m;
        bool had_manifest = pkg_load_manifest(&m);
        bool any = false;
        if (had_manifest && m.count > 0) {
            printf("Packages (jts.json):\n");
            for (int i = 0; i < m.count; i++) {
                printf("  %s <- %s\n", m.deps[i].name, m.deps[i].source);
            }
            any = true;
        }
        pkg_manifest_free(&m);
        /* Installed top-level scrolls */
        char** installed = NULL;
        int icount = 0, icap = 0;
#ifdef _WIN32
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA("scrolls/*.jts", &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (icount == icap) { icap = icap == 0 ? 8 : icap * 2; installed = (char**)realloc(installed, sizeof(char*) * (size_t)icap); }
                installed[icount] = pkg_strdup(fd.cFileName);
                icount++;
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
#else
        DIR* dir = opendir("scrolls");
        if (dir != NULL) {
            struct dirent* ent;
            while ((ent = readdir(dir)) != NULL) {
                size_t eln = strlen(ent->d_name);
                if (eln <= 4 || strcmp(ent->d_name + eln - 4, ".jts") != 0) continue;
                if (icount == icap) { icap = icap == 0 ? 8 : icap * 2; installed = (char**)realloc(installed, sizeof(char*) * (size_t)icap); }
                installed[icount] = pkg_strdup(ent->d_name);
                icount++;
            }
            closedir(dir);
        }
#endif
        if (icount > 0) {
            /* simple insertion sort for stable output */
            for (int i = 1; i < icount; i++) {
                char* key = installed[i];
                int j = i - 1;
                while (j >= 0 && strcmp(installed[j], key) > 0) { installed[j + 1] = installed[j]; j--; }
                installed[j + 1] = key;
            }
            printf("Installed scrolls (scrolls/):\n");
            for (int i = 0; i < icount; i++) {
                size_t ln = strlen(installed[i]);
                installed[i][ln - 4] = '\0';
                printf("  %s\n", installed[i]);
            }
            any = true;
        }
        for (int i = 0; i < icount; i++) free(installed[i]);
        free(installed);
        if (!any) {
            printf("No packages installed.\n");
            printf("Run: jts pkg add <name> <source>\n");
        }
        return 0;
    }

    if (strcmp(sub, "remove") == 0) {
        if (start + 1 >= argc) {
            fprintf(stderr, "Usage: jts pkg remove <name>\n");
            return 1;
        }
        const char* name = argv[start + 1];
        if (!pkg_valid_name(name)) {
            fprintf(stderr, "Error: invalid package name '%s'\n", name);
            return 1;
        }
        PkgManifest m;
        bool had_manifest = pkg_load_manifest(&m);
        int idx = had_manifest ? pkg_manifest_find(&m, name) : -1;
        char dest[512];
        pkg_dest_path(name, dest, sizeof(dest));
        FILE* df = fopen(dest, "rb");
        bool file_exists = df != NULL;
        if (df != NULL) fclose(df);
        if (idx < 0 && !file_exists) {
            fprintf(stderr, "Error: package '%s' is not installed.\n", name);
            pkg_manifest_free(&m);
            return 1;
        }
        if (file_exists) remove(dest);
        if (idx >= 0) {
            free(m.deps[idx].name);
            free(m.deps[idx].source);
            for (int i = idx + 1; i < m.count; i++) m.deps[i - 1] = m.deps[i];
            m.count--;
        }
        if (had_manifest && !pkg_save_manifest(&m)) {
            fprintf(stderr, "Error: cannot write 'jts.json'\n");
            pkg_manifest_free(&m);
            return 1;
        }
        printf("Removed %s\n", name);
        pkg_manifest_free(&m);
        return 0;
    }

    if (strcmp(sub, "update") == 0) {
        const char* only = start + 1 < argc ? argv[start + 1] : NULL;
        PkgManifest m;
        if (!pkg_load_manifest(&m)) {
            fprintf(stderr, "Error: no 'jts.json' manifest found. Run 'jts pkg init' first.\n");
            pkg_manifest_free(&m);
            return 1;
        }
        if (m.count == 0) {
            printf("No dependencies to update.\n");
            pkg_manifest_free(&m);
            return 0;
        }
        int failures = 0;
        bool matched = false;
        for (int i = 0; i < m.count; i++) {
            if (only != NULL && strcmp(m.deps[i].name, only) != 0) continue;
            matched = true;
            char dest[512];
            if (pkg_install_source(m.deps[i].name, m.deps[i].source, dest, sizeof(dest))) {
                printf("Updated %s -> %s\n", m.deps[i].name, dest);
            } else {
                failures++;
            }
        }
        if (only != NULL && !matched) {
            fprintf(stderr, "Error: package '%s' is not a dependency in jts.json.\n", only);
            failures++;
        }
        pkg_manifest_free(&m);
        return failures == 0 ? 0 : 1;
    }

    fprintf(stderr, "Error: unknown pkg command '%s'\n", sub);
    pkg_print_usage();
    return 1;
}

#else
static int jts_pkg_command(int argc, const char* argv[], int start) {
    (void)argc; (void)argv; (void)start;
    fprintf(stderr, "jts pkg is not available in the browser build.\n");
    return 1;
}
#endif

static int jts_init(void) {
    char cwd[1024];
    _getcwd(cwd, sizeof(cwd));

    /* main.jts */
    FILE* f = fopen("main.jts", "r");
    if (f) {
        fclose(f);
        fprintf(stderr, "Error: 'main.jts' already exists in this folder.\n");
        fprintf(stderr, "Run 'jts init' in a new empty folder, or delete main.jts first.\n");
        return 1;
    }

    f = fopen("main.jts", "w");
    if (!f) {
        fprintf(stderr, "Error: cannot create 'main.jts' — check folder permissions.\n");
        return 1;
    }
    fprintf(f,
        "# JTS GO project\n"
        "# Run with: jts main.jts\n"
        "\n"
        "say(\"Hello from JTS GO!\")\n"
        "\n"
        "name = ask(\"What is your name? \")\n"
        "say(\"Welcome, \" + name + \"!\")\n"
    );
    fclose(f);

    printf("Created: main.jts\n");
    printf("\nProject initialized in: %s\n", cwd);
    printf("Run it with: jts main.jts\n");
    return 0;
}

static int jts_new(const char* name) {
    if (name == NULL || name[0] == '\0') {
        fprintf(stderr, "Error: please provide a file name.\n");
        fprintf(stderr, "Usage: jts new calculator\n");
        return 1;
    }

    char path[1024];
    snprintf(path, sizeof(path), "%s.jts", name);

    FILE* f = fopen(path, "r");
    if (f) {
        fclose(f);
        fprintf(stderr, "Error: '%s' already exists.\n", path);
        return 1;
    }

    f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "Error: cannot create '%s'\n", path);
        return 1;
    }
    fprintf(f,
        "# %s\n"
        "# Run with: jts %s\n"
        "\n"
        "say(\"%s\")\n"
        "\n"
        "# TODO: write your code here\n"
        "name = ask(\"What is your name? \")\n"
        "say(\"Hello, \" + name + \"!\")\n",
        name, path, name
    );
    fclose(f);

    printf("Created: %s\n", path);
    printf("Run it with: jts %s\n", path);
    return 0;
}

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>

EMSCRIPTEN_KEEPALIVE
int jts_run_source(const char* source) {
    if (source == NULL) return 1;
    setup_vm_dirs("/");
    init_vm();
    InterpretResult result = interpret((char*)source);
    free_vm();
    if (result == INTERPRET_OK) return 0;
    if (result == INTERPRET_COMPILE_ERROR) return 65;
    return 70;
}

EMSCRIPTEN_KEEPALIVE
int jts_compile_source(const char* source, const char* out_path) {
    if (source == NULL || out_path == NULL) return 1;
    setup_vm_dirs("/");
    init_vm();

    Chunk chunk;
    init_chunk(&chunk);

    if (!compile((char*)source, &chunk)) {
        free_chunk(&chunk);
        free_vm();
        return 65;
    }

    bool ok = save_bytecode(&chunk, out_path);
    free_chunk(&chunk);
    free_vm();
    return ok ? 0 : 74;
}
#endif

int main(int argc, const char* argv[]) {
    set_program_args(argc, argv);
    setup_vm_dirs(argc > 0 ? argv[0] : NULL);
    ToolType tool = detect_tool(argv[0]);

#ifndef __EMSCRIPTEN__
    {
        bool first_is_command_or_file = false;
        if (argc > 1) {
            const char* a1 = argv[1];
            const char* commands[] = {"init", "new", "run", "build", "test", "fmt", "lint", "lsp", "profile", "pkg", "bench",
                "--help", "-h", "--version", "-v", "--update", "-u", "--debug", NULL};
            for (int c = 0; commands[c] != NULL; c++) {
                if (strcmp(a1, commands[c]) == 0) first_is_command_or_file = true;
            }
            size_t a1len = strlen(a1);
            if (a1len > 4 && (strcmp(a1 + a1len - 4, ".jts") == 0 || strcmp(a1 + a1len - 4, ".jbc") == 0)) {
                first_is_command_or_file = true;
            }
        }
        if (!first_is_command_or_file) {
            int erc = try_run_embedded(argc, argv);
            if (erc >= 0) return erc;
        }
    }
#endif

    if (argc == 1) {
        repl();
        return 0;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            print_version();
            return 0;
        }
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        }
        if (strcmp(argv[i], "--update") == 0 || strcmp(argv[i], "-u") == 0) {
            return run_update();
        }
        if (strcmp(argv[i], "--debug") == 0) {
            if (i + 1 < argc) {
                debug_run_file(argv[i + 1]);
                return 0;
            } else {
                fprintf(stderr, "Usage: jts --debug <file.jts>\n");
                return 1;
            }
        }
        if (strcmp(argv[i], "init") == 0) {
            return jts_init();
        }
        if (strcmp(argv[i], "new") == 0) {
            if (i + 1 < argc) {
                return jts_new(argv[i + 1]);
            } else {
                fprintf(stderr, "Usage: jts new <name>\n");
                return 1;
            }
        }
        if (strcmp(argv[i], "run") == 0) {
            if (i + 1 < argc) {
                i++;
                // Build an args array where index 0 is a placeholder (skipped
                // by args()), index 1 = script path, and 2..n are the params.
                // So args() returns [script, param1, param2, ...] and the
                // remaining params are NOT run as separate scripts.
                const char** script_argv = (const char**)calloc(argc - i + 2, sizeof(char*));
                int n = 0;
                script_argv[n++] = argv[0];           // placeholder (exe path)
                script_argv[n++] = argv[i];           // script path at index 1
                for (int k = i + 1; k < argc; k++) {  // remaining params -> script args
                    script_argv[n++] = argv[k];
                }
                script_argv[n] = NULL;
                set_program_args(n, script_argv);
                run_file(argv[i], TOOL_JTS);
                free((void**)script_argv);
                return 0;  // do not run remaining params as scripts
            } else {
                fprintf(stderr, "Usage: jts run <file.jts> [args...]\n");
                return 1;
            }
        }
        if (strcmp(argv[i], "lsp") == 0) {
            return jts_lsp();
        }
        if (strcmp(argv[i], "profile") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Usage: jts profile <file.jts> [--top N]\n");
                return 1;
            }
            const char* profile_path = argv[++i];
            int top_limit = 0;
            if (i + 1 < argc && strcmp(argv[i + 1], "--top") == 0) {
                if (i + 2 < argc) {
                    top_limit = atoi(argv[i + 2]);
                    i += 2;
                } else {
                    fprintf(stderr, "Usage: jts profile <file.jts> [--top N]\n");
                    return 1;
                }
            }
            return profile_run_file(profile_path, top_limit);
        }
        if (strcmp(argv[i], "pkg") == 0) {
            return jts_pkg_command(argc, argv, i + 1);
        }
        if (strcmp(argv[i], "bench") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Usage: jts bench <file.jts> [--runs N]\n");
                return 1;
            }
            const char* bench_path = argv[++i];
            int bench_runs = 5;
            if (i + 1 < argc && strcmp(argv[i + 1], "--runs") == 0) {
                if (i + 2 < argc) {
                    bench_runs = atoi(argv[i + 2]);
                    i += 2;
                } else {
                    fprintf(stderr, "Usage: jts bench <file.jts> [--runs N]\n");
                    return 1;
                }
            }
            if (bench_runs < 1 || bench_runs > 1000) {
                fprintf(stderr, "Error: --runs must be between 1 and 1000\n");
                return 1;
            }
            return bench_run_file(bench_path, bench_runs);
        }
        if (strcmp(argv[i], "fmt") == 0) {
            if (i + 1 < argc) return jts_fmt_file(argv[++i]);
            fprintf(stderr, "Usage: jts fmt <file.jts>\n");
            return 1;
        }
        if (strcmp(argv[i], "lint") == 0) {
            if (i + 1 < argc) return jts_lint_file(argv[++i]);
            fprintf(stderr, "Usage: jts lint <file.jts>\n");
            return 1;
        }
        if (strcmp(argv[i], "test") == 0) {
            const char* dir = "tests";
            if (i + 1 < argc) dir = argv[++i];
            return run_tests(dir);
        }
        if (strcmp(argv[i], "build") == 0) {
            if (i + 1 < argc && strcmp(argv[i + 1], "--exe") == 0) {
#ifndef __EMSCRIPTEN__
                if (i + 2 < argc) {
                    const char* input = argv[i + 2];
                    const char* out = (i + 3 < argc) ? argv[i + 3] : NULL;
                    return build_exe(input, out, argv[0]);
                } else {
                    fprintf(stderr, "Usage: jts build --exe <file.jts> [output]\n");
                    return 1;
                }
#else
                fprintf(stderr, "jts build --exe is not available in the browser build.\n");
                return 1;
#endif
            }
            if (i + 1 < argc) {
                i++;
                run_file(argv[i], TOOL_JTSC);
                continue;
            } else {
                fprintf(stderr, "Usage: jts build <file.jts>\n");
                return 1;
            }
        }
        run_file(argv[i], tool);
    }

    return 0;
}
