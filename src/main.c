#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
            const char* commands[] = {"init", "new", "run", "build", "test", "fmt", "lint",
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
