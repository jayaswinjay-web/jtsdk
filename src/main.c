#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <direct.h>
#else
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
        if (strcmp(argv[i], "build") == 0) {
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
