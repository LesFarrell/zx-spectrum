/* Assembler and debugger-logic tests. Both implementations live inside
   main.c (assembler_core.c and debugger.c are included translation
   units sharing its statics), so this test includes main.c directly
   with WinMain renamed out of the way and exercises the static entry
   points: app_assemble_source for the assembler and the condition /
   breakpoint parsers for the debugger. */
#define WinMain app_test_unused_winmain
#define main app_test_unused_main
#include "../src/main.c"
#undef main
#undef WinMain

#include <stdio.h>

static int failures;

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (0)

static AppState test_app;

/* Assembles `source` at `org` into `output` (caller frees via
   app_assembler_free_binary_output). Returns success. */
static bool assemble_text(const char *source, uint16_t org,
                          AssemblerBinaryOutput *output, char *status, size_t status_size)
{
    AssemblerPreparedSource prepared = {0};
    /* app_assemble_source duplicates the text internally. */
    prepared.text = (char *)source;
    prepared.text_length = strlen(source);
    memset(output, 0, sizeof(*output));
    return app_assemble_source(&test_app, org, &prepared, false, output,
                               status, status_size);
}

static void expect_bytes(const char *source, uint16_t org,
                         const uint8_t *expected, size_t expected_size)
{
    AssemblerBinaryOutput output;
    char status[256] = {0};
    const bool ok = assemble_text(source, org, &output, status, sizeof(status));
    if (!ok)
        fprintf(stderr, "assemble failed: %s\nsource:\n%s\n", status, source);
    CHECK(ok);
    CHECK(output.length == expected_size);
    if (ok && output.length == expected_size)
        CHECK(memcmp(output.bytes, expected, expected_size) == 0);
    CHECK(output.start_address == org);
    app_assembler_free_binary_output(&output);
}

static bool assemble_prepared_text(const char *source, uint16_t org,
                                   AssemblerBinaryOutput *output, char *status, size_t status_size)
{
    AssemblerPreparedSource prepared = {0};
    bool ok;
    memset(output, 0, sizeof(*output));
    if (!app_assembler_prepare_source(&test_app, source, &prepared, status, status_size))
        return false;
    ok = app_assemble_source(&test_app, org, &prepared, false, output, status, status_size);
    app_assembler_free_prepared_source(&prepared);
    return ok;
}

static void expect_bytes_prepared(const char *source, uint16_t org,
                                  const uint8_t *expected, size_t expected_size)
{
    AssemblerBinaryOutput output;
    char status[256] = {0};
    const bool ok = assemble_prepared_text(source, org, &output, status, sizeof(status));
    if (!ok)
        fprintf(stderr, "assemble (prepared) failed: %s\nsource:\n%s\n", status, source);
    CHECK(ok);
    CHECK(output.length == expected_size);
    if (ok && output.length == expected_size)
        CHECK(memcmp(output.bytes, expected, expected_size) == 0);
    CHECK(output.start_address == org);
    app_assembler_free_binary_output(&output);
}

static void test_assembler(void)
{
    /* Basic instruction, label and forward JR branch. */
    {
        static const uint8_t expected[] = {0x3E, 0x42, 0x18, 0x02, 0x00, 0x00, 0x76};
        expect_bytes("ORG $8000\n"
                     "LD A,$42\n"
                     "JR done\n"
                     "DB 0,0\n"
                     "done: HALT\n",
                     0x8000, expected, sizeof(expected));
    }
    /* Backward JR to a label (offset -2). */
    {
        static const uint8_t expected[] = {0x18, 0xFE};
        expect_bytes("ORG $8000\n"
                     "loop: JR loop\n",
                     0x8000, expected, sizeof(expected));
    }
    /* EQU constants and simple expressions. */
    {
        static const uint8_t expected[] = {0x3E, 0x12, 0xC6, 0x01};
        expect_bytes("ORG $8000\n"
                     "VAL EQU $10\n"
                     "LD A,VAL+2\n"
                     "ADD A,1\n",
                     0x8000, expected, sizeof(expected));
    }
    /* DB with a string literal and character literals. */
    {
        static const uint8_t expected[] = {0x41, 0x42, 0x00, 0x43, 0x0A};
        expect_bytes("ORG $8000\n"
                     "DB \"AB\",0,'C',10\n",
                     0x8000, expected, sizeof(expected));
    }
    /* Z80N extensions: NEXTREG (ED 91 nn,n and ED 92 nn) and PIXELDN. */
    {
        static const uint8_t expected[] = {0xED, 0x91, 0x14, 0x42, 0xED, 0x92, 0x14, 0xED, 0x93};
        expect_bytes("ORG $8000\n"
                     "NEXTREG $14,$42\n"
                     "NEXTREG $14,A\n"
                     "PIXELDN\n",
                     0x8000, expected, sizeof(expected));
    }
    /* DEFS reserves zero-filled bytes; DS with fill. */
    {
        static const uint8_t expected[] = {0x00, 0x00, 0x00, 0xFF, 0xFF};
        expect_bytes("ORG $8000\n"
                     "DEFS 3\n"
                     "DB $FF\n"
                     "DS 1,$FF\n",
                     0x8000, expected, sizeof(expected));
    }
    /* Macros: parameter substitution, labelled invocation, nesting. */
    {
        static const uint8_t expected[] = {0x3E, 0x42, 0x3C, 0x3E, 0x01, 0x3C, 0x76};
        expect_bytes_prepared("MACRO loadval,val\n"
                              " LD A,val\n"
                              " INC A\n"
                              "ENDM\n"
                              "ORG $8000\n"
                              " loadval $42\n"
                              " loadval 1\n"
                              " HALT\n",
                              0x8000, expected, sizeof(expected));
    }
    {
        static const uint8_t expected[] = {0x3E, 0x03, 0x3D, 0x20, 0xFD, 0x76};
        expect_bytes_prepared("MACRO countdown\n"
                              "loop2: DEC A\n"
                              " JR NZ,loop2\n"
                              "ENDM\n"
                              "ORG $8000\n"
                              " LD A,3\n"
                              "start: countdown\n"
                              " HALT\n",
                              0x8000, expected, sizeof(expected));
    }
    {
        static const uint8_t expected[] = {0x06, 0x9A, 0x21, 0x34, 0x12, 0x76};
        expect_bytes_prepared("ldrr MACRO reg,val\n"
                              " LD reg,val\n"
                              "ENDM\n"
                              "ORG $8000\n"
                              " ldrr B,$9A\n"
                              " ldrr HL,$1234\n"
                              " HALT\n",
                              0x8000, expected, sizeof(expected));
    }
    {
        static const uint8_t expected[] = {0x3C, 0x3C, 0x76};
        expect_bytes_prepared(".MACRO once\n"
                              " INC A\n"
                              "ENDM\n"
                              "MACRO twice\n"
                              " once\n"
                              " once\n"
                              "ENDM\n"
                              "ORG $8000\n"
                              " twice\n"
                              " HALT\n",
                              0x8000, expected, sizeof(expected));
    }
    /* Macro errors: too many arguments, recursion, unterminated. */
    {
        AssemblerBinaryOutput output;
        char status[256] = {0};
        CHECK(!assemble_prepared_text("MACRO m\n INC A\nENDM\nORG $8000\n m 1\n",
                                      0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
        memset(&output, 0, sizeof(output));
        CHECK(!assemble_prepared_text("MACRO r\n r\nENDM\nORG $8000\n r\n",
                                      0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
        memset(&output, 0, sizeof(output));
        CHECK(!assemble_prepared_text("MACRO u\n INC A\nORG $8000\n u\n",
                                      0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
    }
    /* Undefined label is an error naming the line. */
    {
        AssemblerBinaryOutput output;
        char status[256] = {0};
        CHECK(!assemble_text("ORG $8000\nJR missing\n", 0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
    }
    /* Unknown mnemonic is an error. */
    {
        AssemblerBinaryOutput output;
        char status[256] = {0};
        CHECK(!assemble_text("ORG $8000\nFROBNICATE A\n", 0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
    }
    /* Overlong operands, labels and macro invocations are errors, not
       silently truncated into different (valid-looking) programs. */
    {
        AssemblerBinaryOutput output;
        char status[256] = {0};
        char source[3200];
        size_t cursor;
        strcpy(source, "ORG $8000\nDB ");
        cursor = strlen(source);
        memset(source + cursor, '0', 200);
        source[cursor + 200] = '1';
        source[cursor + 201] = '\n';
        source[cursor + 202] = '\0';
        CHECK(!assemble_text(source, 0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);

        memset(&output, 0, sizeof(output));
        memset(status, 0, sizeof(status));
        strcpy(source, "ORG $8000\n");
        cursor = strlen(source);
        memset(source + cursor, 'a', 70);
        strcpy(source + cursor + 70, ": NOP\n");
        CHECK(!assemble_text(source, 0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);

        memset(&output, 0, sizeof(output));
        memset(status, 0, sizeof(status));
        strcpy(source, "MACRO m\n INC A\nENDM\nORG $8000\n m ");
        cursor = strlen(source);
        memset(source + cursor, '1', 2100);
        strcpy(source + cursor + 2100, "\n");
        CHECK(!assemble_prepared_text(source, 0x8000, &output, status, sizeof(status)));
        CHECK(status[0] != '\0');
        app_assembler_free_binary_output(&output);
    }
    /* TAP writing: two-block CODE file whose header checksum validates. */
    {
        static const uint8_t code[] = {0x3E, 0x42, 0x76};
        const char *path = "build/tests/assembler-out.tap";
        char error[256] = {0};
        uint8_t file_data[128];
        size_t file_size = 0;
        FILE *file;
        CHECK(app_assembler_write_tap_file(path, 0x8000, code, sizeof(code), error, sizeof(error)));
        file = fopen(path, "rb");
        CHECK(file != NULL);
        if (file != NULL)
        {
            uint8_t checksum = 0;
            size_t i;
            file_size = fread(file_data, 1, sizeof(file_data), file);
            fclose(file);
            /* Header block: length 19, flag 0, type 3 (CODE), start 8000h. */
            CHECK(file_size > 21);
            CHECK(file_data[0] == 19 && file_data[1] == 0);
            CHECK(file_data[2] == 0);              /* flag byte */
            CHECK(file_data[3] == 3);              /* CODE */
            CHECK(file_data[14] == 3 && file_data[15] == 0);
            CHECK(file_data[16] == 0x00 && file_data[17] == 0x80);
            for (i = 2; i < 20; ++i)
                checksum ^= file_data[i];
            CHECK(checksum == file_data[20]);
            /* Data block follows: length 5 (flag + code), flag 0xFF, code, checksum. */
            CHECK(file_data[21] == 5 && file_data[22] == 0);
            CHECK(file_data[23] == 0xFF);
            CHECK(file_data[24] == 0x3E && file_data[25] == 0x42 && file_data[26] == 0x76);
            CHECK((uint8_t)(0xFF ^ 0x3E ^ 0x42 ^ 0x76) == file_data[27]);
            CHECK(file_size == 28);
        }
        remove(path);
    }
}

static void test_debugger_numbers(void)
{
    int value = 0;
    CHECK(app_debug_parse_number("8000", &value) && value == 0x8000);
    CHECK(app_debug_parse_number("#127", &value) && value == 127);
    CHECK(app_debug_parse_number("$7F", &value) && value == 0x7F);
    CHECK(app_debug_parse_number("%1010", &value) && value == 10);
    CHECK(app_debug_parse_number("7Fh", &value) && value == 0x7F);
    CHECK(app_debug_parse_number("0x10", &value) && value == 0x10);
    CHECK(app_debug_parse_number("FE", &value) && value == 0xFE);
    CHECK(!app_debug_parse_number("", &value));
    CHECK(!app_debug_parse_number("#", &value));
    CHECK(!app_debug_parse_number("xyz", &value));
    CHECK(!app_debug_parse_number("12xz", &value));
    CHECK(!app_debug_parse_number("#9999999999999999999999", &value));
    CHECK(!app_debug_parse_number("7FFFFFFFFFFFFFFF", &value));
}

static bool eval_long(const char *text, uint16_t pc, long *result)
{
    char error[128] = {0};
    return app_debug_evaluate(&test_app, text, pc, 0x9000, 0xAB, result, error, sizeof(error));
}

static void test_debugger_expressions(void)
{
    long result = 0;
    char error[256] = {0};
    memset(&test_app, 0, sizeof(test_app));
    spectrum_init(&test_app.spec, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&test_app.spec, "src/roms/48.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "debugger test setup failed: %s\n", error);
        CHECK(false);
        return;
    }
    test_app.spec.machine.cpu.a = 0x42;
    test_app.spec.machine.cpu.f = 0x2C;
    test_app.spec.machine.cpu.bc = 0x1234;
    test_app.spec.machine.cpu.hl = 0x8000;
    mem_wr(&test_app.spec.machine.mem, 0x9000, 0xAB);
    mem_wr(&test_app.spec.machine.mem, 0x9001, 0xCD);

    CHECK(eval_long("A==42", 0x8000, &result) && result == 1);
    CHECK(eval_long("A==43", 0x8000, &result) && result == 0);
    CHECK(eval_long("A+1==43", 0x8000, &result) && result == 1);
    CHECK(eval_long("BC==1234", 0x8000, &result) && result == 1);
    CHECK(eval_long("HL==8000", 0x8000, &result) && result == 1);
    CHECK(eval_long("PC==8000", 0x8000, &result) && result == 1);
    CHECK(eval_long("PEEK(9000)==AB", 0x8000, &result) && result == 1);
    CHECK(eval_long("DPEEK(9000)==CDAB", 0x8000, &result) && result == 1);
    CHECK(eval_long("ADDR==9000 && VALUE==AB", 0x8000, &result) && result == 1);
    CHECK(eval_long("NR(14)==0", 0x8000, &result) && result == 1); /* classic: NR reads 0 */
    CHECK(eval_long("(A+2)*2==88", 0x8000, &result) && result == 1);
    CHECK(eval_long("14+28==3C", 0x8000, &result) && result == 1); /* hex arithmetic */
    CHECK(eval_long("ZF==0 && CF==0", 0x8000, &result) && result == 1);
    CHECK(!eval_long("A +", 0x8000, &result));
    CHECK(!eval_long("NOSUCHREG", 0x8000, &result));
    CHECK(!eval_long("1/0", 0x8000, &result));
    CHECK(!eval_long("A==42 junk", 0x8000, &result));
    /* Signed-overflow inputs fail cleanly instead of invoking UB. */
    CHECK(eval_long("7FFFFFFF==7FFFFFFF", 0x8000, &result) && result == 1);
    CHECK(!eval_long("7FFFFFFF+1", 0x8000, &result));
    CHECK(!eval_long("100000*100000", 0x8000, &result));
    CHECK(!eval_long("40000000<<1", 0x8000, &result));
    CHECK(!eval_long("(0-7FFFFFFF-1)/(0-1)", 0x8000, &result));
    CHECK(!eval_long("(0-7FFFFFFF-1)%(0-1)", 0x8000, &result));
    CHECK(!eval_long("-(0-7FFFFFFF-1)", 0x8000, &result));
}

static void test_debugger_points(void)
{
    AppDebugPoint point;
    char error[256] = {0};
    char text[128];

    CHECK(app_debug_parse_point("bp 8000", &point, error, sizeof(error)));
    CHECK(point.kind == APP_DEBUG_POINT_EXEC && point.start == 0x8000 && point.end == 0x8000);
    CHECK(point.enabled && point.value < 0 && point.hit_target == 1);
    CHECK(app_debug_point_covers(&point, 0x8000));
    CHECK(!app_debug_point_covers(&point, 0x8001));
    app_debug_format_point(&point, text, sizeof(text));
    CHECK(strcmp(text, "bp 8000") == 0);

    CHECK(app_debug_parse_point("bw 9000-9FFF =42", &point, error, sizeof(error)));
    CHECK(point.kind == APP_DEBUG_POINT_WRITE && point.start == 0x9000 && point.end == 0x9FFF);
    CHECK(point.value == 0x42);
    CHECK(app_debug_point_covers(&point, 0x9ABC));

    /* Port breakpoints with a byte range match the low port byte. */
    CHECK(app_debug_parse_point("bo FE", &point, error, sizeof(error)));
    CHECK(point.kind == APP_DEBUG_POINT_OUT && point.end == 0xFE);
    CHECK(app_debug_point_covers(&point, 0x12FE));
    CHECK(!app_debug_point_covers(&point, 0x12FF));

    CHECK(app_debug_parse_point("bp 8000 if A==42", &point, error, sizeof(error)));
    CHECK(strcmp(point.condition, "A==42") == 0);

    CHECK(app_debug_parse_point("bp 8000 hits 3 off", &point, error, sizeof(error)));
    CHECK(point.hit_target == 3 && !point.enabled);

    CHECK(!app_debug_parse_point("xx 8000", &point, error, sizeof(error)));
    CHECK(!app_debug_parse_point("bp ZZZZ", &point, error, sizeof(error)));
    CHECK(!app_debug_parse_point("bp", &point, error, sizeof(error)));
    CHECK(!app_debug_parse_point("bp 9000-8000", &point, error, sizeof(error)));

    /* Only one breakpoint per address (per kind): duplicates and
       overlapping ranges are rejected, other kinds may coexist. */
    {
        static AppState points_app;
        AppDebugPoint duplicate;

        CHECK(app_debug_parse_point("bp 8000", &point, error, sizeof(error)));
        CHECK(app_debug_add_point(&points_app, &point));
        CHECK(points_app.debug.point_count == 1);
        CHECK(app_debug_parse_point("bp 8000", &duplicate, error, sizeof(error)));
        CHECK(!app_debug_add_point(&points_app, &duplicate));
        CHECK(app_debug_parse_point("bp 8000 if A==42", &duplicate, error, sizeof(error)));
        CHECK(!app_debug_add_point(&points_app, &duplicate));
        CHECK(app_debug_parse_point("bp 8000-8001", &duplicate, error, sizeof(error)));
        CHECK(!app_debug_add_point(&points_app, &duplicate));
        CHECK(points_app.debug.point_count == 1);
        /* The command box reports the conflict instead of stacking. */
        CHECK(!app_debug_run_command(&points_app, "bp 8000", error, sizeof(error)));
        CHECK(strstr(error, "already covers") != NULL);
        /* A different kind at the same address is a different point. */
        CHECK(app_debug_parse_point("bw 8000", &duplicate, error, sizeof(error)));
        CHECK(app_debug_add_point(&points_app, &duplicate));
        CHECK(points_app.debug.point_count == 2);
        /* Port byte range conflicts with the same low byte wide range. */
        CHECK(app_debug_parse_point("bo FE", &duplicate, error, sizeof(error)));
        CHECK(app_debug_add_point(&points_app, &duplicate));
        CHECK(app_debug_parse_point("bo 12FE", &duplicate, error, sizeof(error)));
        CHECK(!app_debug_add_point(&points_app, &duplicate));
        CHECK(points_app.debug.point_count == 3);
        /* Toggle removes the existing single-address point, including a
           conditional one, instead of adding a second breakpoint. */
        CHECK(app_debug_toggle_simple_point(&points_app, APP_DEBUG_POINT_EXEC, 0x8000));
        CHECK(points_app.debug.point_count == 2);
        CHECK(app_debug_parse_point("bp 8000 if A==42", &duplicate, error, sizeof(error)));
        CHECK(app_debug_add_point(&points_app, &duplicate));
        CHECK(app_debug_toggle_simple_point(&points_app, APP_DEBUG_POINT_EXEC, 0x8000));
        CHECK(points_app.debug.point_count == 2);
        CHECK(app_debug_toggle_simple_point(&points_app, APP_DEBUG_POINT_EXEC, 0x8000));
        CHECK(points_app.debug.point_count == 3);
    }
}

static void test_debugger_disassembly(void)
{
    char error[256] = {0};
    char text[64];
    uint16_t length = 0;
    static const struct {
        uint16_t address;
        const char *expected;
        uint16_t expected_length;
    } cases[] = {
        {0x8000, "LD A,42h", 2},
        {0x8002, "JR 8002h", 2},
        {0x8004, "LDIR", 2},
        {0x8006, "BIT 0,(IX+2)", 4},
        {0x800A, "JP (HL)", 1},
        {0x800B, "LD BC,1234h", 3},
    };
    memset(&test_app, 0, sizeof(test_app));
    spectrum_init(&test_app.spec, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&test_app.spec, "src/roms/48.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "disassembly test setup failed: %s\n", error);
        CHECK(false);
        return;
    }
    mem_wr(&test_app.spec.machine.mem, 0x8000, 0x3E);
    mem_wr(&test_app.spec.machine.mem, 0x8001, 0x42);
    mem_wr(&test_app.spec.machine.mem, 0x8002, 0x18);
    mem_wr(&test_app.spec.machine.mem, 0x8003, 0xFE);
    mem_wr(&test_app.spec.machine.mem, 0x8004, 0xED);
    mem_wr(&test_app.spec.machine.mem, 0x8005, 0xB0);
    mem_wr(&test_app.spec.machine.mem, 0x8006, 0xDD);
    mem_wr(&test_app.spec.machine.mem, 0x8007, 0xCB);
    mem_wr(&test_app.spec.machine.mem, 0x8008, 0x02);
    mem_wr(&test_app.spec.machine.mem, 0x8009, 0x46);
    mem_wr(&test_app.spec.machine.mem, 0x800A, 0xE9);
    mem_wr(&test_app.spec.machine.mem, 0x800B, 0x01);
    mem_wr(&test_app.spec.machine.mem, 0x800C, 0x34);
    mem_wr(&test_app.spec.machine.mem, 0x800D, 0x12);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        app_debug_decode_instruction_partial(&test_app, cases[i].address,
                                             text, sizeof(text), &length);
        if (strcmp(text, cases[i].expected) != 0 || length != cases[i].expected_length)
            fprintf(stderr, "decode %04X: got '%s' (%u) expected '%s' (%u)\n",
                    cases[i].address, text, length,
                    cases[i].expected, cases[i].expected_length);
        CHECK(strcmp(text, cases[i].expected) == 0);
        CHECK(length == cases[i].expected_length);
    }
}

static void test_debugger_tracking(void)
{
    AppState *app = &test_app;
    char error[256] = {0};
    memset(app, 0, sizeof(*app));
    spectrum_init(&app->spec, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&app->spec, "src/roms/48.rom", NULL, error, sizeof(error))) {
        CHECK(false);
        return;
    }
    /* A sample in the middle of LD IX,nn must show the prefix address. */
    static const uint8_t program[] = {0xDD, 0x21, 0x34, 0x12, 0x00, 0x76};
    for (unsigned i = 0; i < sizeof(program); ++i)
        app_debug_mem_wr(app, (uint16_t)(0x8000 + i), program[i]);
    app_debug_start_at_address(app, 0x8000, false);
    spectrum_exec_ticks(&app->spec, 11);
    CHECK(app_debug_cpu(app)->pc > 0x8001);
    CHECK(app_debug_current_pc(app) == 0x8000);
    app_debug_view_pc(app);
    app_debug_refresh_running(app, 100);
    CHECK(app->debug.debugger_last_refresh_ms == 100);
    app_debug_refresh_running(app, 199);
    CHECK(app->debug.debugger_last_refresh_ms == 100);
    app_debug_set_view_address(app, 0x9000, false);
    app_debug_refresh_running(app, 200);
    CHECK(app->debug.debugger_view_address == 0x9000);
    CHECK(app->debug.debugger_last_refresh_ms == 100);
    app_debug_pause(app);
    CHECK(app_debug_current_pc(app) == 0x8004);
    CHECK(app_debug_cpu(app)->ix == 0x1234);
    app_debug_view_pc(app);
    app_debug_refresh_running(app, 300);
    CHECK(app->debug.debugger_last_refresh_ms == 100);
    app_debug_step_instruction(app);
    CHECK(app_debug_current_pc(app) == 0x8005);

    /* Split a real watched store between its write and the next M1. */
    app_debug_mem_wr(app, 0x8100, 0x32);
    app_debug_mem_wr(app, 0x8101, 0x00);
    app_debug_mem_wr(app, 0x8102, 0x90);
    app_debug_start_at_address(app, 0x8100, false);
    CHECK(app_debug_toggle_simple_point(app, APP_DEBUG_POINT_WRITE, 0x9000));
    app->debug.debugger_hwnd = CreateWindowA("STATIC", "", 0, 0, 0, 0, 0,
        HWND_MESSAGE, NULL, GetModuleHandleA(NULL), NULL);
    CHECK(app->debug.debugger_hwnd != NULL);
    app_debug_arm(app, true);
    for (int i = 0; i < 20 && !app->debug.access_pending; ++i)
        spectrum_exec_ticks(&app->spec, 1);
    app_debug_arm(app, false);
    CHECK(app->debug.access_pending);
    app_debug_run_frame(app, false);
    CHECK(app->debug.paused && app->debug.point_hit);
    CHECK(app_debug_current_pc(app) == 0x8103);
    CHECK(strstr(app->debug.hit_text, "PC 8100") != NULL);

    /* End a slice on a fetch with a two-hit breakpoint. The pre-frame
       check must not count the same fetch twice before the next NOP. */
    app_debug_mem_wr(app, 0x8200, 0x00);
    app_debug_mem_wr(app, 0x8201, 0x00);
    app_debug_mem_wr(app, 0x8202, 0x76);
    app_debug_start_at_address(app, 0x8200, false);
    CHECK(app_debug_toggle_simple_point(app, APP_DEBUG_POINT_EXEC, 0x8201));
    CHECK(app_debug_toggle_simple_point(app, APP_DEBUG_POINT_EXEC, 0x8202));
    app->debug.points[1].hit_target = 2;
    app_debug_arm(app, true);
    for (int i = 0; i < 12 && app->debug.points[1].hits == 0; ++i)
        spectrum_exec_ticks(&app->spec, 1);
    app_debug_arm(app, false);
    CHECK(app_debug_at_instruction_boundary(app));
    CHECK(app_debug_current_pc(app) == 0x8201);
    app_debug_run_frame(app, false);
    CHECK(app->debug.points[1].hits == 1);
    CHECK(app->debug.paused && app_debug_current_pc(app) == 0x8202);
    DestroyWindow(app->debug.debugger_hwnd);
    app->debug.debugger_hwnd = NULL;
    app_debug_free_storage(app);
}

static void test_debugger_options(void)
{
    char error[256] = {0};
    memset(&test_app, 0, sizeof(test_app));
    spectrum_init(&test_app.spec, SPECTRUM_MODEL_48K);
    if (!spectrum_load_roms(&test_app.spec, "src/roms/48.rom", NULL, error, sizeof(error)))
    {
        fprintf(stderr, "debugger options setup failed: %s\n", error);
        CHECK(false);
        return;
    }
    test_app.spec.machine.cpu.a = 0x42;
    /* DJNZ at 8000h, LDIR at 8002h, CALL at 8004h. */
    mem_wr(&test_app.spec.machine.mem, 0x8000, 0x10);
    mem_wr(&test_app.spec.machine.mem, 0x8001, 0xFE);
    mem_wr(&test_app.spec.machine.mem, 0x8002, 0xED);
    mem_wr(&test_app.spec.machine.mem, 0x8003, 0xB0);
    mem_wr(&test_app.spec.machine.mem, 0x8004, 0xCD);
    mem_wr(&test_app.spec.machine.mem, 0x8005, 0x00);
    mem_wr(&test_app.spec.machine.mem, 0x8006, 0x80);

    test_app.debug.step_over_loops = true;
    CHECK(app_debug_is_step_over_candidate(&test_app, 0x8000));
    CHECK(app_debug_is_step_over_candidate(&test_app, 0x8002));
    CHECK(app_debug_is_step_over_candidate(&test_app, 0x8004));
    test_app.debug.step_over_loops = false;
    CHECK(!app_debug_is_step_over_candidate(&test_app, 0x8000));
    CHECK(!app_debug_is_step_over_candidate(&test_app, 0x8002));
    CHECK(app_debug_is_step_over_candidate(&test_app, 0x8004));

    /* Invalid breakpoint conditions break by default, or not at all
       when the option is off (and then do not count as hits). */
    {
        AppDebugPoint point;
        memset(&point, 0, sizeof(point));
        point.kind = APP_DEBUG_POINT_EXEC;
        point.start = point.end = 0x8000;
        point.enabled = true;
        point.value = -1;
        point.hit_target = 1;
        strcpy(point.condition, "1/0");
        test_app.debug.break_on_invalid_condition = true;
        CHECK(app_debug_point_triggers(&test_app, &point, 0x8000, 0x8000, 0));
        CHECK(point.hits == 1);
        point.hits = 0;
        test_app.debug.break_on_invalid_condition = false;
        CHECK(!app_debug_point_triggers(&test_app, &point, 0x8000, 0x8000, 0));
        CHECK(point.hits == 0);
    }

    /* Step-out captures the return address at the stack top. */
    test_app.spec.machine.cpu.sp = 0x9000;
    mem_wr(&test_app.spec.machine.mem, 0x9000, 0x00);
    mem_wr(&test_app.spec.machine.mem, 0x9001, 0x85);
    test_app.debug.step_out_to_return = true;
    app_debug_step_out(&test_app);
    CHECK(test_app.debug.step_out_active);
    CHECK(test_app.debug.step_out_return_valid);
    CHECK(test_app.debug.step_out_return_address == 0x8500);
    test_app.debug.step_out_to_return = false;
    app_debug_step_out(&test_app);
    CHECK(!test_app.debug.step_out_return_valid);
}

static void test_startup_media(void)
{
    static const char *const extensions[] = {
        "NEX", "SNX", "NSTATE", "ZIP", "TAP", "TZX", "PZX", "MDR", "RMD",
        "DSK", "MGT", "IMG", "D40", "D80", "TRD", "SCL", "SAD", "SDF",
        "OPD", "OPU", "FDI", "UDI", "TD0", "SCR", "Z80", "SNA", "SZX"
    };
    /* Exercise the shared dispatcher without starting asynchronous workers
       or reading a real file. A question mark is invalid in Windows paths. */
    test_app.tape_load_in_progress = true;
    for (size_t i = 0; i < _countof(extensions); ++i)
    {
        char path[MAX_PATH], error[256] = {0};
        char *args[] = {"zx-spectrum.exe", path};
        const char *rom_a, *rom_b, *media, *disk2;
        SpectrumModel model;
        bool explicit_model, disciple, explicit_disciple;
        snprintf(path, sizeof(path), "C:\\Test Folder\\missing?.%s", extensions[i]);
        CHECK(app_parse_args(2, args, &model, &explicit_model, &rom_a, &rom_b,
                             &media, &disk2, &disciple, &explicit_disciple));
        CHECK(media == path && !rom_a && !rom_b && !disk2);
        CHECK(!app_load_media_path(NULL, &test_app, path, false, error, sizeof(error)));
        if (!error[0] || strstr(error, "Unsupported file type"))
        {
            fprintf(stderr, "Unexpected startup result for %s: %s\n", path, error);
            ++failures;
        }
    }
    test_app.tape_load_in_progress = false;
}

int main(void)
{
    test_startup_media();
    test_assembler();
    test_debugger_numbers();
    test_debugger_expressions();
    test_debugger_points();
    test_debugger_disassembly();
    test_debugger_options();
    test_debugger_tracking();
    if (failures == 0)
        puts("Startup media, assembler and debugger checks passed.");
    return failures != 0;
}
