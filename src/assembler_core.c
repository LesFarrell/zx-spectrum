/* Split from main.c: assembler core implementation. Included by main.c. */

#include <errno.h>
#include <limits.h>

static char *app_trim_inplace(char *text)
{
    char *start = text;
    char *end;

    while (*start != '\0' && isspace((unsigned char)*start))
    {
        start++;
    }

    end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1]))
    {
        end--;
    }
    *end = '\0';
    return start;
}

/* Returns true when the apostrophe at cursor belongs to the AF' register name
   rather than opening a quoted literal. */
static bool app_is_af_shadow_apostrophe(const char *text, const char *cursor)
{
    if (cursor - text < 2 ||
        toupper((unsigned char)cursor[-2]) != 'A' ||
        toupper((unsigned char)cursor[-1]) != 'F')
    {
        return false;
    }
    return cursor - text == 2 || !(isalnum((unsigned char)cursor[-3]) || cursor[-3] == '_');
}

/* Removes assembler comments introduced by ';' from a source line unless the
   marker appears inside a single- or double-quoted string literal. */
static void app_strip_comment(char *text)
{
    bool in_single = false;
    bool in_double = false;

    for (char *cursor = text; *cursor != '\0'; ++cursor)
    {
        if (*cursor == '\'' && !in_double)
        {
            if (!in_single && app_is_af_shadow_apostrophe(text, cursor))
            {
                continue;
            }
            in_single = !in_single;
        }
        else if (*cursor == '"' && !in_single)
        {
            in_double = !in_double;
        }
        else if (!in_single && !in_double && (*cursor == ';' || (*cursor == '/' && cursor[1] == '/')))
        {
            *cursor = '\0';
            return;
        }
    }
}

/* Returns true when two ASCII strings match irrespective of case. */
static bool app_equals_ignore_case(const char *lhs, const char *rhs)
{
    return _stricmp(lhs, rhs) == 0;
}

/* Copies the next token into an upper-case destination buffer and returns the
   number of source characters that were consumed from the input line. */
static size_t app_read_upper_token(const char *text, char *token, size_t token_size)
{
    size_t length = 0;

    while (
        text[length] != '\0' &&
        !isspace((unsigned char)text[length]) &&
        text[length] != ',' &&
        text[length] != '(')
    {
        if (length + 1 < token_size)
        {
            token[length] = (char)toupper((unsigned char)text[length]);
        }
        length++;
    }

    if (token_size > 0)
    {
        size_t copy_length = (length < token_size - 1) ? length : (token_size - 1);
        token[copy_length] = '\0';
    }
    return length;
}

/* Reads a byte from the currently mapped Spectrum address space so the
   debugger can inspect RAM, ROM, and paged banks through one view. */

static int app_read_operand_strict(
    char **text,
    char *operand,
    size_t operand_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    char *cursor;
    char *start;
    bool in_single = false;
    bool in_double = false;

    if (text == NULL || *text == NULL)
    {
        return 0;
    }

    start = *text;
    while (*start != '\0' && isspace((unsigned char)*start))
    {
        start++;
    }
    if (*start == '\0')
    {
        *text = start;
        return 0;
    }
    if (*start == ',')
    {
        snprintf(error_buffer, error_buffer_size, "Missing operand before comma.");
        return -1;
    }

    cursor = start;
    while (*cursor != '\0')
    {
        if (*cursor == '\'' && !in_double)
        {
            in_single = !in_single;
        }
        else if (*cursor == '"' && !in_single)
        {
            in_double = !in_double;
        }
        else if (*cursor == ',' && !in_single && !in_double)
        {
            break;
        }
        cursor++;
    }

    {
        size_t length = (size_t)(cursor - start);
        if (length >= operand_size)
        {
            snprintf(error_buffer, error_buffer_size, "Operand is too long.");
            return -1;
        }
        memcpy(operand, start, length);
        operand[length] = '\0';
    }
    {
        char *trimmed = app_trim_inplace(operand);
        if (trimmed != operand)
        {
            memmove(operand, trimmed, strlen(trimmed) + 1);
        }
    }
    if (operand[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "Missing operand.");
        return -1;
    }

    if (*cursor == ',')
    {
        char *next = cursor + 1;
        while (*next != '\0' && isspace((unsigned char)*next))
        {
            next++;
        }
        if (*next == '\0')
        {
            snprintf(error_buffer, error_buffer_size, "Missing operand after comma.");
            return -1;
        }
        if (*next == ',')
        {
            snprintf(error_buffer, error_buffer_size, "Missing operand between commas.");
            return -1;
        }
        *text = next;
    }
    else
    {
        *text = cursor;
    }
    return 1;
}

/* Reports a clear syntax error when an instruction receives the wrong number
   of operands for the specific form supported by the mini assembler. */
static bool app_require_operand_count(
    const char *mnemonic,
    int actual_count,
    int min_count,
    int max_count,
    char *error_buffer,
    size_t error_buffer_size)
{
    if (actual_count < min_count || actual_count > max_count)
    {
        if (min_count == max_count)
        {
            snprintf(
                error_buffer,
                error_buffer_size,
                "%s expects %d operand%s.",
                mnemonic,
                min_count,
                min_count == 1 ? "" : "s");
        }
        else
        {
            snprintf(
                error_buffer,
                error_buffer_size,
                "%s expects %d or %d operands.",
                mnemonic,
                min_count,
                max_count);
        }
        return false;
    }
    return true;
}

/* Parses a simple assembler numeric literal in decimal, hex, binary, or as a
   quoted character literal such as `'A'`. */
static bool app_parse_number_limit(const char *text, int *value, long long maximum)
{
    char token[128];
    char *end = NULL;
    long long parsed;
    bool negative = false;
    int base = 10;
    size_t length;

    if (snprintf(token, sizeof(token), "%s", text) >= (int)sizeof(token))
    {
        return false;
    }
    {
        char *trimmed = app_trim_inplace(token);
        if (trimmed != token)
        {
            memmove(token, trimmed, strlen(trimmed) + 1);
        }
    }

    length = strlen(token);
    if (length == 0)
    {
        return false;
    }

    if (token[0] == '-' || token[0] == '+')
    {
        negative = token[0] == '-';
        memmove(token, token + 1, strlen(token));
        length = strlen(token);
        if (length == 0)
        {
            return false;
        }
    }

    if ((token[0] == '\'' || token[0] == '"') && length >= 3 && token[length - 1] == token[0])
    {
        if (length != 3)
        {
            return false;
        }
        *value = negative ? -(unsigned char)token[1] : (unsigned char)token[1];
        return true;
    }

    if (token[0] == '$' || token[0] == '#')
    {
        memmove(token, token + 1, strlen(token));
        base = 16;
    }
    else if (length > 2 && token[0] == '0' && (token[1] == 'x' || token[1] == 'X'))
    {
        memmove(token, token + 2, strlen(token) - 1);
        base = 16;
    }
    else if (token[0] == '%')
    {
        memmove(token, token + 1, strlen(token));
        base = 2;
    }
    else if (length > 1 && (token[length - 1] == 'h' || token[length - 1] == 'H'))
    {
        token[length - 1] = '\0';
        base = 16;
    }
    else if (length > 1 && (token[length - 1] == 'b' || token[length - 1] == 'B'))
    {
        token[length - 1] = '\0';
        base = 2;
    }

    if (token[0] == '\0')
    {
        return false;
    }
    errno = 0;
    parsed = strtoll(token, &end, base);
    if (errno == ERANGE || end == token || *end != '\0')
    {
        return false;
    }
    if (negative)
    {
        parsed = -parsed;
    }
    if (parsed < INT_MIN || parsed > maximum)
    {
        return false;
    }
    *value = (int)(uint32_t)parsed;
    return true;
}

static bool app_parse_number(const char *text, int *value)
{
    return app_parse_number_limit(text, value, INT_MAX);
}

/* Returns true when the character is valid at the start of a label name. */
static bool app_is_label_start_char(char ch)
{
    return isalpha((unsigned char)ch) || ch == '_' || ch == '.' || ch == '?';
}

/* Returns true when the character is valid after the first label character. */
static bool app_is_label_char(char ch)
{
    return isalnum((unsigned char)ch) || ch == '_' || ch == '.' || ch == '?' || ch == '$';
}

/* Returns true when a symbol name matches the assembler's identifier rules. */
static bool app_is_symbol_name(const char *text)
{
    if (text == NULL || !app_is_label_start_char(text[0]))
    {
        return false;
    }
    for (size_t i = 1; text[i] != '\0'; ++i)
    {
        if (!app_is_label_char(text[i]))
        {
            return false;
        }
    }
    return true;
}

/* Reports why a symbol name is invalid so assembler diagnostics can point to
   naming rules instead of falling back to unrelated mnemonic errors. */
static void app_format_invalid_symbol_error(
    const char *name,
    char *error_buffer,
    size_t error_buffer_size)
{
    snprintf(
        error_buffer,
        error_buffer_size,
        "Invalid symbol name: %s. Use letters, digits, '_', '.', '?', or '$'; the first character cannot be a digit.",
        name != NULL ? name : "");
}

/* Looks up a previously defined label by name and returns its table index. */
static int app_find_label_index(const AssemblerContext *ctx, const char *name)
{
    for (size_t i = 0; i < ctx->label_count; ++i)
    {
        if (_stricmp(ctx->labels[i].name, name) == 0)
        {
            return (int)i;
        }
    }
    return -1;
}

/* Looks up a previously defined constant by name and returns its table index. */
static int app_find_constant_index(const AssemblerContext *ctx, const char *name)
{
    for (size_t i = 0; i < ctx->constant_count; ++i)
    {
        if (_stricmp(ctx->constants[i].name, name) == 0)
        {
            return (int)i;
        }
    }
    return -1;
}

/* Defines a label at the current assembly address during pass 1 and verifies
   that pass 2 sees the same symbol layout. */
static bool app_define_label(
    AssemblerContext *ctx,
    const char *name,
    uint16_t address,
    char *error_buffer,
    size_t error_buffer_size)
{
    int existing_index = app_find_label_index(ctx, name);

    if (ctx->pass == 1)
    {
        if (existing_index >= 0)
        {
            snprintf(error_buffer, error_buffer_size, "Duplicate label: %s", name);
            return false;
        }
        if (app_find_constant_index(ctx, name) >= 0)
        {
            snprintf(error_buffer, error_buffer_size, "Symbol already defined as a constant: %s", name);
            return false;
        }
        if (ctx->label_count >= sizeof(ctx->labels) / sizeof(ctx->labels[0]))
        {
            snprintf(error_buffer, error_buffer_size, "Too many labels in assembler source.");
            return false;
        }
        snprintf(ctx->labels[ctx->label_count].name, sizeof(ctx->labels[ctx->label_count].name), "%s", name);
        ctx->labels[ctx->label_count].address = address;
        ctx->label_count++;
        return true;
    }

    if (existing_index < 0)
    {
        snprintf(error_buffer, error_buffer_size, "Unknown label during second pass: %s", name);
        return false;
    }
    if (ctx->labels[existing_index].address != address)
    {
        snprintf(error_buffer, error_buffer_size, "Label address changed between passes: %s", name);
        return false;
    }
    return true;
}

/* Defines a named constant during pass 1 and verifies pass 2 sees the same
   value so `EQU` symbols stay stable across both assembly passes. */
static bool app_define_constant(
    AssemblerContext *ctx,
    const char *name,
    int value,
    char *error_buffer,
    size_t error_buffer_size)
{
    int existing_index = app_find_constant_index(ctx, name);

    if (ctx->pass == 1)
    {
        if (existing_index >= 0)
        {
            snprintf(error_buffer, error_buffer_size, "Duplicate constant: %s", name);
            return false;
        }
        if (app_find_label_index(ctx, name) >= 0)
        {
            snprintf(error_buffer, error_buffer_size, "Symbol already defined as a label: %s", name);
            return false;
        }
        if (ctx->constant_count >= sizeof(ctx->constants) / sizeof(ctx->constants[0]))
        {
            snprintf(error_buffer, error_buffer_size, "Too many constants in assembler source.");
            return false;
        }
        snprintf(ctx->constants[ctx->constant_count].name, sizeof(ctx->constants[ctx->constant_count].name), "%s", name);
        ctx->constants[ctx->constant_count].value = value;
        ctx->constant_count++;
        return true;
    }

    if (existing_index < 0)
    {
        snprintf(error_buffer, error_buffer_size, "Unknown constant during second pass: %s", name);
        return false;
    }
    if (ctx->constants[existing_index].value != value)
    {
        snprintf(error_buffer, error_buffer_size, "Constant value changed between passes: %s", name);
        return false;
    }
    return true;
}

/* Parses a traditional `NAME EQU value` constant definition and adds it to
   the active symbol table when present on the current line. */
static bool app_parse_equ_definition(
    AssemblerContext *ctx,
    char *text,
    bool *handled,
    char *error_buffer,
    size_t error_buffer_size)
{
    char name[64];
    char directive[32];
    char operand[256];
    AssemblerValue value;
    char *cursor;
    char *operand_cursor;
    size_t name_chars;
    size_t directive_chars;
    int operand_result;

    if (handled != NULL)
    {
        *handled = false;
    }
    if (ctx == NULL || text == NULL)
    {
        return false;
    }

    name_chars = app_read_upper_token(text, name, sizeof(name));
    if (name_chars == 0)
    {
        return true;
    }

    cursor = text + name_chars;
    if (*cursor == '\0' || !isspace((unsigned char)*cursor))
    {
        return true;
    }
    while (*cursor != '\0' && isspace((unsigned char)*cursor))
    {
        cursor++;
    }

    directive_chars = app_read_upper_token(cursor, directive, sizeof(directive));
    if (directive_chars == 0 || (strcmp(directive, "EQU") && strcmp(directive, ".EQU")))
    {
        return true;
    }
    if (handled != NULL)
    {
        *handled = true;
    }
    if (!app_is_symbol_name(name))
    {
        app_format_invalid_symbol_error(name, error_buffer, error_buffer_size);
        return false;
    }

    operand_cursor = cursor + directive_chars;
    operand_result = app_read_operand_strict(&operand_cursor, operand, sizeof(operand), error_buffer, error_buffer_size);
    if (operand_result <= 0)
    {
        if (operand_result == 0)
        {
            snprintf(error_buffer, error_buffer_size, "EQU expects 1 operand.");
        }
        return false;
    }
    {
        const int extra_result = app_read_operand_strict(
            &operand_cursor,
            directive,
            sizeof(directive),
            error_buffer,
            error_buffer_size);
        if (extra_result > 0)
        {
            snprintf(error_buffer, error_buffer_size, "EQU expects 1 operand.");
            return false;
        }
        if (extra_result < 0)
        {
            return false;
        }
    }
    if (!app_parse_value(ctx, operand, &value))
    {
        snprintf(error_buffer, error_buffer_size, "Invalid EQU value: %s", operand);
        return false;
    }
    if (!value.resolved)
    {
        snprintf(error_buffer, error_buffer_size, "EQU requires an already-defined value: %s", operand);
        return false;
    }
    return app_define_constant(ctx, name, value.value, error_buffer, error_buffer_size);
}

/* Consumes one leading `label:` definition from the current line if present. */
static bool app_parse_leading_label(char **text, char *label, size_t label_size)
{
    char *cursor;
    char *name_end;
    size_t length;

    if (text == NULL || *text == NULL)
    {
        return false;
    }

    cursor = *text;
    if (!app_is_label_start_char(*cursor))
    {
        return false;
    }

    name_end = cursor + 1;
    while (app_is_label_char(*name_end))
    {
        name_end++;
    }
    length = (size_t)(name_end - cursor);

    while (*name_end != '\0' && isspace((unsigned char)*name_end))
    {
        name_end++;
    }
    if (*name_end != ':')
    {
        return false;
    }

    if (label_size > 0)
    {
        if (length >= label_size)
        {
            /* Too long to store: refuse the label instead of silently
               defining it under a truncated name. Callers treat this
               as "no label here" and the line then fails parsing. */
            return false;
        }
        memcpy(label, cursor, length);
        label[length] = '\0';
    }

    *text = name_end + 1;
    return true;
}

/* Normalize directive spellings only in mnemonic position, never in symbols. */
static size_t app_read_mnemonic(const char *text, char *token, size_t capacity)
{
    static const struct { const char *alias; const char *name; } aliases[] = {
        {"BYTE", "DB"}, {"DEFB", "DB"}, {"DEFM", "DB"}, {"DM", "DB"},
        {"WORD", "DW"}, {"DEFW", "DW"}, {"BLOCK", "DS"}, {"DEFP", "DP"},
        {"DWORD", "DD"}, {"DEFD", "DD"}
    };
    size_t consumed = app_read_upper_token(text, token, capacity);
    if (token[0] == '.')
    {
        memmove(token, token + 1, strlen(token));
    }
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); ++i)
    {
        if (strcmp(token, aliases[i].alias) == 0)
        {
            snprintf(token, capacity, "%s", aliases[i].name);
            break;
        }
    }
    return consumed;
}

/* Scans assembler source for the first explicit ORG directive so assembly can
   start from source-defined addresses without separate UI state. */
static bool app_assembler_find_source_org(const char *source, uint16_t *out_address)
{
    AssemblerContext ctx;
    char *mutable_source;
    char *cursor;
    char *line;

    memset(&ctx, 0, sizeof(ctx));
    ctx.pass = 1;

    mutable_source = _strdup(source);
    if (mutable_source == NULL)
    {
        return false;
    }

    cursor = mutable_source;
    while (cursor != NULL && *cursor != '\0')
    {
        char *line_end = strchr(cursor, '\n');
        char mnemonic[32];
        char operand[128];
        char label[64];
        char *text;
        size_t mnemonic_chars;
        int org_value;

        line = cursor;
        if (line_end != NULL)
        {
            *line_end = '\0';
            cursor = line_end + 1;
        }
        else
        {
            cursor = NULL;
        }

        {
            size_t line_length = strlen(line);
            if (line_length > 0 && line[line_length - 1] == '\r')
            {
                line[line_length - 1] = '\0';
            }
        }

        app_strip_comment(line);
        text = app_trim_inplace(line);
        if (*text == '\0')
        {
            continue;
        }
        while (app_parse_leading_label(&text, label, sizeof(label)))
        {
            char label_error[256];

            /* Register the stripped label just like pass 1 does so a later
               `NAME EQU earlierLabel` on the ORG scan can resolve it. */
            if (!app_define_label(&ctx, label, ctx.address, label_error, sizeof(label_error)))
            {
                free(mutable_source);
                return false;
            }
            text = app_trim_inplace(text);
            if (*text == '\0')
            {
                break;
            }
        }
        if (*text == '\0')
        {
            continue;
        }
        {
            bool handled_equ = false;
            char scan_error[256];

            if (!app_parse_equ_definition(&ctx, text, &handled_equ, scan_error, sizeof(scan_error)))
            {
                free(mutable_source);
                return false;
            }
            if (handled_equ)
            {
                continue;
            }
        }

        mnemonic_chars = app_read_mnemonic(text, mnemonic, sizeof(mnemonic));
        text += mnemonic_chars;
        text = app_trim_inplace(text);
        if (!app_equals_ignore_case(mnemonic, "ORG"))
        {
            continue;
        }
        operand[0] = '\0';
        if (*text != '\0')
        {
            char *operand_cursor = text;
            if (app_read_operand_strict(&operand_cursor, operand, sizeof(operand), mnemonic, sizeof(mnemonic)) <= 0)
            {
                continue;
            }
        }
        {
            AssemblerValue value;

            if (!app_parse_value(&ctx, operand, &value) || !value.resolved)
            {
                continue;
            }
            org_value = value.value;
        }
        if (org_value >= 0 && org_value <= 0xFFFF)
        {
            *out_address = (uint16_t)org_value;
            free(mutable_source);
            return true;
        }
    }

    free(mutable_source);
    return false;
}

/* Resolves an assembler value token as either a numeric literal or a label.
   During pass 1 forward label references are accepted as unresolved zeros. */
static bool app_parse_value(
    const AssemblerContext *ctx,
    const char *text,
    AssemblerValue *out_value)
{
    char token[128];
    char atom[128];
    char operators[128];
    AssemblerValue values[128];
    size_t value_count = 0;
    size_t operator_count = 0;
    const char *cursor;
    int numeric_value;
    int constant_index;
    int label_index;

    if (snprintf(token, sizeof(token), "%s", text) >= (int)sizeof(token))
    {
        return false;
    }
    {
        char *trimmed = app_trim_inplace(token);
        if (trimmed != token)
        {
            memmove(token, trimmed, strlen(trimmed) + 1);
        }
    }
    if (token[0] == '\0')
    {
        return false;
    }

    cursor = token;
    while (*cursor != '\0')
    {
        const char *start;
        size_t atom_length;
        AssemblerValue atom_value;

        while (isspace((unsigned char)*cursor))
        {
            cursor++;
        }
        start = cursor;
        if ((*cursor == '+' || *cursor == '-') && value_count == 0)
        {
            cursor++;
        }
        while (*cursor != '\0' && *cursor != '+' && *cursor != '-' && *cursor != '*' && *cursor != '&')
        {
            /* Operator characters inside quoted literals such as '-' are data. */
            if (*cursor == '\'' || *cursor == '"')
            {
                const char *close = strchr(cursor + 1, *cursor);
                if (close != NULL)
                {
                    cursor = close + 1;
                    continue;
                }
            }
            cursor++;
        }
        atom_length = (size_t)(cursor - start);
        while (atom_length > 0 && isspace((unsigned char)start[atom_length - 1]))
        {
            atom_length--;
        }
        if (atom_length == 0 || atom_length >= sizeof(atom))
        {
            return false;
        }
        memcpy(atom, start, atom_length);
        atom[atom_length] = '\0';

        const bool is_number = app_parse_number(atom, &numeric_value);
        const bool is_symbol = app_is_symbol_name(atom);

        if (is_symbol)
        {
            constant_index = app_find_constant_index(ctx, atom);
            label_index = app_find_label_index(ctx, atom);
            if (constant_index >= 0 || label_index >= 0)
            {
                atom_value.value = constant_index >= 0
                    ? ctx->constants[constant_index].value
                    : ctx->labels[label_index].address;
                atom_value.resolved = true;
                atom_value.numeric_literal = false;
            }
            else if (ctx->pass == 1)
            {
                /* A name that is not defined yet is an unresolved forward
                   reference (estimated at zero) rather than a hex/binary
                   constant, so a genuinely undefined symbol such as `BADH`
                   cannot silently assemble as 0xBAD. */
                atom_value.value = 0;
                atom_value.resolved = false;
                atom_value.numeric_literal = false;
            }
            else
            {
                /* Still undefined on the final pass: fail the assembly so the
                   user gets a diagnostic instead of a wrong constant. */
                return false;
            }
        }
        else if (is_number)
        {
            atom_value.value = numeric_value;
            atom_value.resolved = true;
            atom_value.numeric_literal = true;
        }
        else if (strcmp(atom, "$") == 0)
        {
            atom_value.value = ctx->address;
            atom_value.resolved = true;
            atom_value.numeric_literal = false;
        }
        else
        {
            return false;
        }
        if (value_count >= sizeof(values) / sizeof(values[0]))
        {
            return false;
        }
        values[value_count++] = atom_value;

        while (isspace((unsigned char)*cursor))
        {
            cursor++;
        }
        if (*cursor != '\0')
        {
            if (operator_count >= sizeof(operators) / sizeof(operators[0]))
            {
                return false;
            }
            operators[operator_count++] = *cursor++;
        }
    }

    if (value_count == 0 || operator_count + 1 != value_count)
    {
        return false;
    }

    /* Apply multiplication before addition/subtraction, then bitwise AND. */
    for (size_t i = 0; i < operator_count;)
    {
        if (operators[i] == '*')
        {
            const int64_t result = (int64_t)values[i].value * values[i + 1].value;
            if (result < INT_MIN || result > INT_MAX)
            {
                return false;
            }
            values[i].value = (int)result;
            values[i].resolved = values[i].resolved && values[i + 1].resolved;
            values[i].numeric_literal = values[i].numeric_literal && values[i + 1].numeric_literal;
            memmove(&values[i + 1], &values[i + 2], (value_count - i - 2) * sizeof(values[0]));
            memmove(&operators[i], &operators[i + 1], (operator_count - i - 1) * sizeof(operators[0]));
            value_count--;
            operator_count--;
        }
        else
        {
            i++;
        }
    }
    for (size_t i = 0; i < operator_count;)
    {
        if (operators[i] == '+' || operators[i] == '-')
        {
            const int64_t result = operators[i] == '+'
                ? (int64_t)values[i].value + values[i + 1].value
                : (int64_t)values[i].value - values[i + 1].value;
            if (result < INT_MIN || result > INT_MAX)
            {
                return false;
            }
            values[i].value = (int)result;
            values[i].resolved = values[i].resolved && values[i + 1].resolved;
            values[i].numeric_literal = values[i].numeric_literal && values[i + 1].numeric_literal;
            memmove(&values[i + 1], &values[i + 2], (value_count - i - 2) * sizeof(values[0]));
            memmove(&operators[i], &operators[i + 1], (operator_count - i - 1) * sizeof(operators[0]));
            value_count--;
            operator_count--;
        }
        else
        {
            i++;
        }
    }
    for (size_t i = 0; i < operator_count; ++i)
    {
        if (operators[i] != '&')
        {
            return false;
        }
        values[0].value &= values[i + 1].value;
        values[0].resolved = values[0].resolved && values[i + 1].resolved;
        values[0].numeric_literal = values[0].numeric_literal && values[i + 1].numeric_literal;
    }
    *out_value = values[0];
    return true;
}

/* Returns the 8-bit register code used by most primary Z80 opcodes, including
   `(HL)` for memory-indirect forms. */
static int app_parse_reg8(const char *text)
{
    static const char *names[] = {"B", "C", "D", "E", "H", "L", "(HL)", "A"};
    if (app_equals_ignore_case(text, "(HL)"))
    {
        return 6;
    }
    for (int i = 0; i < 8; ++i)
    {
        if (app_equals_ignore_case(text, names[i]))
        {
            return i;
        }
    }
    return -1;
}

/* Returns the standard BC/DE/HL/SP register-pair code used by many 16-bit
   Z80 instructions. */
static int app_parse_reg16(const char *text)
{
    static const char *names[] = {"BC", "DE", "HL", "SP"};
    for (int i = 0; i < 4; ++i)
    {
        if (app_equals_ignore_case(text, names[i]))
        {
            return i;
        }
    }
    return -1;
}

/* Returns the register-pair code accepted by ADD IX,rr and ADD IY,rr. The
   prefixed opcode uses the index register itself where unprefixed ADD HL,rr
   uses HL, so accepting the spelling HL here would silently change meaning. */
static int app_parse_index_reg16(const char *text, const char *index_name)
{
    if (app_equals_ignore_case(text, "BC"))
    {
        return 0;
    }
    if (app_equals_ignore_case(text, "DE"))
    {
        return 1;
    }
    if (app_equals_ignore_case(text, index_name))
    {
        return 2;
    }
    if (app_equals_ignore_case(text, "SP"))
    {
        return 3;
    }
    return -1;
}

/* Returns the BC/DE/HL/AF register-pair code used by PUSH and POP. */
static int app_parse_reg16_push(const char *text)
{
    static const char *names[] = {"BC", "DE", "HL", "AF"};
    for (int i = 0; i < 4; ++i)
    {
        if (app_equals_ignore_case(text, names[i]))
        {
            return i;
        }
    }
    return -1;
}

/* Maps a condition mnemonic such as `NZ` or `C` to its Z80 condition code. */
static int app_parse_condition(const char *text)
{
    static const char *names[] = {"NZ", "Z", "NC", "C", "PO", "PE", "P", "M"};
    for (int i = 0; i < 8; ++i)
    {
        if (app_equals_ignore_case(text, names[i]))
        {
            return i;
        }
    }
    return -1;
}

/* Parses a `(nn)` absolute memory operand and returns the enclosed address. */
static bool app_parse_indirect_address(
    const AssemblerContext *ctx,
    const char *text,
    AssemblerValue *value)
{
    char token[128];
    char *inner;
    size_t length;

    snprintf(token, sizeof(token), "%s", text);
    {
        char *trimmed = app_trim_inplace(token);
        if (trimmed != token)
        {
            memmove(token, trimmed, strlen(trimmed) + 1);
        }
    }

    length = strlen(token);
    if (length < 3 || token[0] != '(' || token[length - 1] != ')')
    {
        return false;
    }
    token[length - 1] = '\0';
    inner = app_trim_inplace(token + 1);

    /* `(nn)` is the absolute-memory form. Register-indirect operands such as
       `(HL)` and `(BC)` must fall through to their dedicated instruction
       encodings instead of being treated as forward label references. */
    if (
        app_equals_ignore_case(inner, "HL") ||
        app_equals_ignore_case(inner, "BC") ||
        app_equals_ignore_case(inner, "DE") ||
        app_equals_ignore_case(inner, "SP") ||
        app_equals_ignore_case(inner, "IX") ||
        app_equals_ignore_case(inner, "IY"))
    {
        return false;
    }

    return app_parse_value(ctx, inner, value);
}

/* Parses `(IX+d)` and `(IY+d)` operands used by indexed Z80 instructions. */
static bool app_parse_indexed_operand(
    const AssemblerContext *ctx,
    const char *text,
    uint8_t *prefix,
    AssemblerValue *displacement)
{
    char token[128];
    char expression[128];
    char *inner;
    const char *suffix;
    size_t length;

    snprintf(token, sizeof(token), "%s", text);
    {
        char *trimmed = app_trim_inplace(token);
        if (trimmed != token)
        {
            memmove(token, trimmed, strlen(trimmed) + 1);
        }
    }
    length = strlen(token);
    if (length < 4 || token[0] != '(' || token[length - 1] != ')')
    {
        return false;
    }
    token[length - 1] = '\0';
    inner = app_trim_inplace(token + 1);
    if (_strnicmp(inner, "IX", 2) == 0)
    {
        *prefix = 0xDD;
    }
    else if (_strnicmp(inner, "IY", 2) == 0)
    {
        *prefix = 0xFD;
    }
    else
    {
        return false;
    }
    suffix = inner + 2;
    while (isspace((unsigned char)*suffix))
    {
        suffix++;
    }
    if (*suffix == '\0')
    {
        displacement->value = 0;
        displacement->resolved = true;
        displacement->numeric_literal = true;
        return true;
    }
    if (*suffix != '+' && *suffix != '-')
    {
        return false;
    }
    if (*suffix == '+')
    {
        snprintf(expression, sizeof(expression), "%s", suffix + 1);
    }
    else
    {
        snprintf(expression, sizeof(expression), "0%s", suffix);
    }
    return app_parse_value(ctx, expression, displacement);
}

/* Emits bytes into the active Spectrum address space while rejecting writes to
   ROM or beyond the 16-bit address range. */
static bool app_assemble_write_bytes(
    AssemblerContext *ctx,
    const uint8_t *bytes,
    size_t length,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t next_address;

    if (length == 0)
    {
        return true;
    }
    if (ctx->address < 0x4000)
    {
        snprintf(error_buffer, error_buffer_size, "Assembler writes are limited to RAM at 4000h-FFFFh.");
        return false;
    }
    if (ctx->address_exhausted || (size_t)ctx->address + length > 0x10000u)
    {
        snprintf(error_buffer, error_buffer_size, "Assembled bytes run past FFFFh.");
        return false;
    }
    if (ctx->pass == 2 && ctx->output != NULL)
    {
        size_t required;
        size_t expected_address;
        uint8_t *new_bytes;

        if (!ctx->output->has_start_address)
        {
            ctx->output->start_address = ctx->address;
            ctx->output->has_start_address = true;
        }
        else
        {
            expected_address = (size_t)ctx->output->start_address + ctx->output->length;
            if (expected_address != (size_t)ctx->address)
            {
                snprintf(
                    error_buffer,
                    error_buffer_size,
                    "TAP export requires one contiguous output range without ORG jumps.");
                return false;
            }
        }

        required = ctx->output->length + length;
        if (required > ctx->output->capacity)
        {
            size_t new_capacity = ctx->output->capacity > 0 ? ctx->output->capacity : 256;
            while (new_capacity < required)
            {
                new_capacity *= 2;
            }
            new_bytes = (uint8_t *)realloc(ctx->output->bytes, new_capacity);
            if (new_bytes == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Out of memory.");
                return false;
            }
            ctx->output->bytes = new_bytes;
            ctx->output->capacity = new_capacity;
        }
        memcpy(ctx->output->bytes + ctx->output->length, bytes, length);
        ctx->output->length += length;
    }
    if (ctx->pass == 2 && ctx->write_to_machine)
    {
        const size_t max_writes = SIZE_MAX / sizeof(*ctx->writes);
        if (length > max_writes - ctx->write_count)
        {
            snprintf(error_buffer, error_buffer_size, "Assembly output is too large.");
            return false;
        }
        const size_t required = ctx->write_count + length;
        if (required > ctx->write_capacity)
        {
            size_t capacity = ctx->write_capacity <= max_writes / 2
                                  ? ctx->write_capacity * 2 : max_writes;
            if (capacity < required)
            {
                capacity = required;
            }
            AssemblerWrite *writes = realloc(ctx->writes, capacity * sizeof(*writes));
            if (writes == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Out of memory staging assembler output.");
                return false;
            }
            ctx->writes = writes;
            ctx->write_capacity = capacity;
        }
        for (size_t i = 0; i < length; ++i)
        {
            ctx->writes[ctx->write_count + i] =
                (AssemblerWrite){(uint16_t)(ctx->address + i), bytes[i]};
        }
        ctx->write_count = required;
    }
    next_address = (size_t)ctx->address + length;
    if (next_address == 0x10000u)
    {
        ctx->address_exhausted = true;
    }
    else
    {
        ctx->address = (uint16_t)next_address;
    }
    return true;
}

/* Emits one repeated byte value for large DEFS-style reservations without
   relying on the per-line scratch buffer size. */
static bool app_assemble_fill_bytes(
    AssemblerContext *ctx,
    size_t count,
    uint8_t fill_value,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t chunk[256];
    size_t remaining = count;

    memset(chunk, fill_value, sizeof(chunk));
    while (remaining > 0)
    {
        size_t chunk_size = remaining > sizeof(chunk) ? sizeof(chunk) : remaining;
        if (!app_assemble_write_bytes(ctx, chunk, chunk_size, error_buffer, error_buffer_size))
        {
            return false;
        }
        remaining -= chunk_size;
    }
    return true;
}

/* Parses a `DB` item, allowing both numeric literals and quoted ASCII
   strings, and appends the resulting bytes to the output buffer. */
static bool app_assemble_db_item(
    const AssemblerContext *ctx,
    const char *operand,
    uint8_t *bytes,
    size_t *length,
    size_t max_length,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t operand_length = strlen(operand);
    AssemblerValue value;

    if (operand_length >= 2 && (operand[0] == '\'' || operand[0] == '"') && operand[operand_length - 1] == operand[0])
    {
        for (size_t i = 1; i + 1 < operand_length; ++i)
        {
            if (*length >= max_length)
            {
                snprintf(error_buffer, error_buffer_size, "Line expands beyond the assembler output buffer.");
                return false;
            }
            bytes[(*length)++] = (uint8_t)operand[i];
        }
        return true;
    }

    if (!app_parse_value(ctx, operand, &value))
    {
        snprintf(error_buffer, error_buffer_size, "Invalid DB value: %s", operand);
        return false;
    }
    if (ctx->pass == 2 && (value.value < -128 || value.value > 255))
    {
        snprintf(error_buffer, error_buffer_size, "Invalid DB value: %s", operand);
        return false;
    }
    if (*length >= max_length)
    {
        snprintf(error_buffer, error_buffer_size, "Line expands beyond the assembler output buffer.");
        return false;
    }
    bytes[(*length)++] = (uint8_t)value.value;
    return true;
}

/* Encodes one assembler line from the mini-assembler supported by the UI. */
/* True when an operand names a Z80 register, so Z80N forms that take an
   immediate (ADD rr,nn and PUSH nn) never swallow a register by mistake. */
static bool app_is_register_name(const char *text)
{
    static const char *names[] = {
        "A", "B", "C", "D", "E", "H", "L", "I", "R", "F",
        "AF", "AF'", "BC", "DE", "HL", "SP", "IX", "IY",
        "IXH", "IXL", "IYH", "IYL", "HX", "LX", "HY", "LY",
        "XH", "XL", "YH", "YL"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i)
    {
        if (app_equals_ignore_case(text, names[i]))
        {
            return true;
        }
    }
    return false;
}

/* Parses an 8-bit operand for a Z80N instruction. */
static bool app_parse_z80n_byte(
    AssemblerContext *ctx,
    const char *mnemonic,
    const char *text,
    uint8_t *out,
    char *error_buffer,
    size_t error_buffer_size)
{
    AssemblerValue value;
    if (app_is_register_name(text) || !app_parse_value(ctx, text, &value))
    {
        snprintf(error_buffer, error_buffer_size, "Invalid %s operand: %s", mnemonic, text);
        return false;
    }
    if (ctx->pass == 2 && (value.value < -128 || value.value > 255))
    {
        snprintf(error_buffer, error_buffer_size, "%s operand is out of range: %s", mnemonic, text);
        return false;
    }
    *out = (uint8_t)value.value;
    return true;
}

/* Assembles the ZX Spectrum Next (Z80N) extended instructions. These are
   all ED-prefixed opcodes that do nothing useful on other Spectrum models.
   Forms shared with standard mnemonics (ADD, PUSH, JP) are only claimed when
   their operands match a Z80N encoding; everything else is left to the
   standard Z80 assembler and *handled stays false. */
static bool app_assemble_z80n(
    AssemblerContext *ctx,
    const char *mnemonic,
    const char *lhs,
    const char *rhs,
    int operand_count,
    uint8_t *bytes,
    size_t *length,
    bool *handled,
    char *error_buffer,
    size_t error_buffer_size)
{
    /* Mnemonic, ED opcode, and the operand spellings it accepts. Implied
       operands may also be omitted, as most Next assemblers allow. */
    static const struct
    {
        const char *mnemonic;
        uint8_t opcode;
        const char *lhs;
        const char *rhs;
    } implied[] = {
        {"SWAPNIB", 0x23, "A", NULL},
        {"MIRROR", 0x24, "A", NULL},
        {"BSLA", 0x28, "DE", "B"},
        {"BSRA", 0x29, "DE", "B"},
        {"BSRL", 0x2A, "DE", "B"},
        {"BSRF", 0x2B, "DE", "B"},
        {"BRLC", 0x2C, "DE", "B"},
        {"MUL", 0x30, "D", "E"},
        {"OUTINB", 0x90, NULL, NULL},
        {"PIXELDN", 0x93, NULL, NULL},
        {"PIXELAD", 0x94, NULL, NULL},
        {"SETAE", 0x95, NULL, NULL},
        {"LDIX", 0xA4, NULL, NULL},
        {"LDWS", 0xA5, NULL, NULL},
        {"LDDX", 0xAC, NULL, NULL},
        {"LDIRX", 0xB4, NULL, NULL},
        {"LDPIRX", 0xB7, NULL, NULL},
        {"LDDRX", 0xBC, NULL, NULL}};
    AssemblerValue value;

    *handled = false;
    for (size_t i = 0; i < sizeof(implied) / sizeof(implied[0]); ++i)
    {
        if (!app_equals_ignore_case(mnemonic, implied[i].mnemonic))
        {
            continue;
        }
        *handled = true;
        if (operand_count != 0 &&
            !(implied[i].lhs != NULL && app_equals_ignore_case(lhs, implied[i].lhs) &&
              ((implied[i].rhs == NULL && operand_count == 1) ||
               (implied[i].rhs != NULL && operand_count == 2 &&
                app_equals_ignore_case(rhs, implied[i].rhs)))))
        {
            if (implied[i].lhs == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "%s takes no operands.", implied[i].mnemonic);
            }
            else if (implied[i].rhs == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported %s form; use %s %s.",
                         implied[i].mnemonic, implied[i].mnemonic, implied[i].lhs);
            }
            else
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported %s form; use %s %s,%s.",
                         implied[i].mnemonic, implied[i].mnemonic, implied[i].lhs, implied[i].rhs);
            }
            return false;
        }
        bytes[(*length)++] = 0xED;
        bytes[(*length)++] = implied[i].opcode;
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "TEST"))
    {
        uint8_t operand;
        *handled = true;
        if (!app_require_operand_count("TEST", operand_count, 1, 1, error_buffer, error_buffer_size) ||
            !app_parse_z80n_byte(ctx, "TEST", lhs, &operand, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[(*length)++] = 0xED;
        bytes[(*length)++] = 0x27;
        bytes[(*length)++] = operand;
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "NEXTREG"))
    {
        uint8_t reg;
        *handled = true;
        if (!app_require_operand_count("NEXTREG", operand_count, 2, 2, error_buffer, error_buffer_size) ||
            !app_parse_z80n_byte(ctx, "NEXTREG", lhs, &reg, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[(*length)++] = 0xED;
        if (app_equals_ignore_case(rhs, "A"))
        {
            bytes[(*length)++] = 0x92;
            bytes[(*length)++] = reg;
        }
        else
        {
            uint8_t data;
            if (!app_parse_z80n_byte(ctx, "NEXTREG", rhs, &data, error_buffer, error_buffer_size))
            {
                return false;
            }
            bytes[(*length)++] = 0x91;
            bytes[(*length)++] = reg;
            bytes[(*length)++] = data;
        }
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "JP") && operand_count == 1 &&
        app_equals_ignore_case(lhs, "(C)"))
    {
        *handled = true;
        bytes[(*length)++] = 0xED;
        bytes[(*length)++] = 0x98;
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "ADD") && operand_count == 2)
    {
        static const char *pairs[] = {"HL", "DE", "BC"};
        for (unsigned pair = 0; pair < 3; ++pair)
        {
            if (!app_equals_ignore_case(lhs, pairs[pair]))
            {
                continue;
            }
            if (app_equals_ignore_case(rhs, "A"))
            {
                /* ADD HL,A / ADD DE,A / ADD BC,A */
                *handled = true;
                bytes[(*length)++] = 0xED;
                bytes[(*length)++] = (uint8_t)(0x31 + pair);
                return true;
            }
            if (!app_is_register_name(rhs) && rhs[0] != '(')
            {
                /* ADD HL,nn / ADD DE,nn / ADD BC,nn (little-endian) */
                *handled = true;
                if (!app_parse_value(ctx, rhs, &value))
                {
                    snprintf(error_buffer, error_buffer_size, "Invalid ADD operand: %s", rhs);
                    return false;
                }
                if (ctx->pass == 2 && (value.value < -32768 || value.value > 0xFFFF))
                {
                    snprintf(error_buffer, error_buffer_size, "ADD operand is out of range: %s", rhs);
                    return false;
                }
                bytes[(*length)++] = 0xED;
                bytes[(*length)++] = (uint8_t)(0x34 + pair);
                bytes[(*length)++] = (uint8_t)value.value;
                bytes[(*length)++] = (uint8_t)(value.value >> 8);
                return true;
            }
        }
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "PUSH") && operand_count == 1 &&
        !app_is_register_name(lhs))
    {
        /* PUSH nn stores its operand big-endian, unlike every other Z80
           immediate word. */
        *handled = true;
        if (!app_parse_value(ctx, lhs, &value))
        {
            snprintf(error_buffer, error_buffer_size, "Invalid PUSH operand: %s", lhs);
            return false;
        }
        if (ctx->pass == 2 && (value.value < -32768 || value.value > 0xFFFF))
        {
            snprintf(error_buffer, error_buffer_size, "PUSH operand is out of range: %s", lhs);
            return false;
        }
        bytes[(*length)++] = 0xED;
        bytes[(*length)++] = 0x8A;
        bytes[(*length)++] = (uint8_t)(value.value >> 8);
        bytes[(*length)++] = (uint8_t)value.value;
        return true;
    }
    return true;
}

static bool app_assemble_line(
    AssemblerContext *ctx,
    char *line,
    const AssemblerSourceLocation *location,
    char *error_buffer,
    size_t error_buffer_size)
{
    AssemblerValue value;
    AssemblerValue fill;
    char mnemonic[32];
    char label[64];
    char lhs[128];
    char rhs[128];
    char extra[128];
    char *operands;
    uint8_t *file_data = NULL;
    uint8_t bytes[256];
    size_t file_size = 0;
    size_t length = 0;
    size_t mnemonic_chars;
    int operand_count = 0;
    int operand_result;

    app_strip_comment(line);
    operands = app_trim_inplace(line);
    if (*operands == '\0')
    {
        return true;
    }

    while (app_parse_leading_label(&operands, label, sizeof(label)))
    {
        if (!app_define_label(ctx, label, ctx->address, error_buffer, error_buffer_size))
        {
            return false;
        }
        operands = app_trim_inplace(operands);
        if (*operands == '\0')
        {
            return true;
        }
    }

    {
        bool handled_equ = false;

        if (!app_parse_equ_definition(ctx, operands, &handled_equ, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (handled_equ)
        {
            return true;
        }
    }

    mnemonic_chars = app_read_mnemonic(operands, mnemonic, sizeof(mnemonic));
    operands += mnemonic_chars;
    operands = app_trim_inplace(operands);
    lhs[0] = '\0';
    rhs[0] = '\0';
    extra[0] = '\0';
    bool byte_list = !strcmp(mnemonic, "DB") || !strcmp(mnemonic, "DC") ||
        !strcmp(mnemonic, "DZ") || !strcmp(mnemonic, "DP");
    size_t width = !strcmp(mnemonic, "DW") ? 2 : !strcmp(mnemonic, "D24") ? 3 : !strcmp(mnemonic, "DD") ? 4 : 0;
    if (*operands != '\0' && !byte_list && !width)
    {
        char *operand_cursor = operands;
        operand_result = app_read_operand_strict(&operand_cursor, lhs, sizeof(lhs), error_buffer, error_buffer_size);
        if (operand_result < 0)
        {
            return false;
        }
        if (operand_result > 0)
        {
            operand_count = 1;
            operand_result = app_read_operand_strict(&operand_cursor, rhs, sizeof(rhs), error_buffer, error_buffer_size);
            if (operand_result < 0)
            {
                return false;
            }
            if (operand_result > 0)
            {
                operand_count = 2;
                operand_result = app_read_operand_strict(&operand_cursor, extra, sizeof(extra), error_buffer, error_buffer_size);
                if (operand_result < 0)
                {
                    return false;
                }
                if (operand_result > 0)
                {
                    snprintf(error_buffer, error_buffer_size, "Too many operands for %s.", mnemonic);
                    return false;
                }
            }
        }
    }

    if (app_equals_ignore_case(mnemonic, "ORG"))
    {
        if (!app_require_operand_count("ORG", operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_parse_value(ctx, lhs, &value) || !value.resolved || value.value < 0 || value.value > 0xFFFF)
        {
            snprintf(error_buffer, error_buffer_size, "Invalid ORG address: %s", lhs);
            return false;
        }
        ctx->address = (uint16_t)value.value;
        ctx->address_exhausted = false;
        return true;
    }

    if (byte_list)
    {
        char *cursor = operands;
        char operand[256];
        bool length_prefixed = !strcmp(mnemonic, "DP");
        bool terminated = !strcmp(mnemonic, "DZ");
        length = length_prefixed ? 1 : 0;
        operand_count = 0;
        while ((operand_result = app_read_operand_strict(&cursor, operand, sizeof(operand), error_buffer, error_buffer_size)) > 0)
        {
            operand_count++;
            size_t before = length;
            if (!app_assemble_db_item(ctx, operand, bytes, &length, sizeof(bytes) - terminated, error_buffer, error_buffer_size))
            {
                return false;
            }
            if (!strcmp(mnemonic, "DC") && length > before &&
                (operand[0] == '"' || (operand[0] == '\'' && length - before > 1)))
            {
                bytes[length - 1] |= 0x80;
            }
        }
        if (operand_result < 0)
        {
            return false;
        }
        if (operand_count == 0)
        {
            snprintf(error_buffer, error_buffer_size, "%s expects at least 1 operand.", mnemonic);
            return false;
        }
        if (length_prefixed)
        {
            bytes[0] = (uint8_t)(length - 1);
        }
        if (terminated)
        {
            bytes[length++] = 0;
        }
        if (!app_assemble_write_bytes(ctx, bytes, length, error_buffer, error_buffer_size))
        {
            return false;
        }
        ctx->total_written += length;
        return true;
    }

    if (width)
    {
        char *cursor = operands;
        char operand[256];
        operand_count = 0;
        while ((operand_result = app_read_operand_strict(&cursor, operand, sizeof(operand), error_buffer, error_buffer_size)) > 0)
        {
            operand_count++;
            if ((!app_parse_value(ctx, operand, &value) &&
                    !(width == 4 && !app_is_symbol_name(operand) && app_parse_number_limit(operand, &value.value, UINT32_MAX))) ||
                (ctx->pass == 2 && width == 2 && (value.value < -32768 || value.value > 0xFFFF)) ||
                (ctx->pass == 2 && width == 3 && (value.value < -16777216 || value.value > 0xFFFFFF)))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid %s value: %s", mnemonic, operand);
                return false;
            }
            if (length + width > sizeof(bytes))
            {
                snprintf(error_buffer, error_buffer_size, "Line expands beyond the assembler output buffer.");
                return false;
            }
            for (size_t i = 0; i < width; ++i)
            {
                bytes[length++] = (uint8_t)((uint32_t)value.value >> (8 * i));
            }
        }
        if (operand_result < 0)
        {
            return false;
        }
        if (operand_count == 0)
        {
            snprintf(error_buffer, error_buffer_size, "%s expects at least 1 operand.", mnemonic);
            return false;
        }
        if (!app_assemble_write_bytes(ctx, bytes, length, error_buffer, error_buffer_size))
        {
            return false;
        }
        ctx->total_written += length;
        return true;
    }

    bool align = !strcmp(mnemonic, "ALIGN");
    if (align || app_equals_ignore_case(mnemonic, "DEFS") || app_equals_ignore_case(mnemonic, "DS"))
    {
        size_t reserve_count;
        uint8_t fill_value = 0;

        if (align && operand_count == 0)
        {
            strcpy(lhs, "4");
            operand_count = 1;
        }
        if (!app_require_operand_count(mnemonic, operand_count, 1, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_parse_value(ctx, lhs, &value) || !value.resolved || value.value < 0)
        {
            snprintf(error_buffer, error_buffer_size, "%s requires an already-defined non-negative count: %s", mnemonic, lhs);
            return false;
        }
        reserve_count = (size_t)value.value;
        if (align)
        {
            if (!reserve_count || reserve_count > 32768 || (reserve_count & (reserve_count - 1)))
            {
                snprintf(error_buffer, error_buffer_size, "ALIGN expects a power of two from 1 to 32768.");
                return false;
            }
            reserve_count = (reserve_count - ctx->address % reserve_count) % reserve_count;
        }
        if (rhs[0] != '\0')
        {
            if (!app_parse_value(ctx, rhs, &fill))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid %s fill value: %s", mnemonic, rhs);
                return false;
            }
            if (ctx->pass == 2 && (!fill.resolved || fill.value < -128 || fill.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid %s fill value: %s", mnemonic, rhs);
                return false;
            }
            fill_value = (uint8_t)fill.value;
        }
        if (!app_assemble_fill_bytes(ctx, reserve_count, fill_value, error_buffer, error_buffer_size))
        {
            return false;
        }
        ctx->total_written += reserve_count;
        return true;
    }

    if (app_equals_ignore_case(mnemonic, "INCBIN"))
    {
        char path[MAX_PATH];

        if (!app_require_operand_count("INCBIN", operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_assembler_resolve_source_path(
                location != NULL ? location->path : NULL,
                lhs,
                "INCBIN",
                path,
                sizeof(path),
                error_buffer,
                error_buffer_size))
        {
            return false;
        }
        if (!app_read_file_all(path, &file_data, &file_size, error_buffer, error_buffer_size, "binary"))
        {
            return false;
        }
        if (!app_assemble_write_bytes(ctx, file_data, file_size, error_buffer, error_buffer_size))
        {
            free(file_data);
            return false;
        }
        ctx->total_written += file_size;
        free(file_data);
        return true;
    }

    {
        bool handled_z80n = false;

        if (!app_assemble_z80n(ctx, mnemonic, lhs, rhs, operand_count, bytes, &length,
                               &handled_z80n, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (handled_z80n)
        {
            if (!app_assemble_write_bytes(ctx, bytes, length, error_buffer, error_buffer_size))
            {
                return false;
            }
            ctx->total_written += length;
            return true;
        }
    }

    if (app_equals_ignore_case(mnemonic, "NOP"))
    {
        if (!app_require_operand_count("NOP", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x00;
    }
    else if (app_equals_ignore_case(mnemonic, "HALT"))
    {
        if (!app_require_operand_count("HALT", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x76;
    }
    else if (app_equals_ignore_case(mnemonic, "DI"))
    {
        if (!app_require_operand_count("DI", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0xF3;
    }
    else if (app_equals_ignore_case(mnemonic, "EI"))
    {
        if (!app_require_operand_count("EI", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0xFB;
    }
    else if (app_equals_ignore_case(mnemonic, "SCF"))
    {
        if (!app_require_operand_count("SCF", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x37;
    }
    else if (app_equals_ignore_case(mnemonic, "CCF"))
    {
        if (!app_require_operand_count("CCF", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x3F;
    }
    else if (app_equals_ignore_case(mnemonic, "CPL"))
    {
        if (!app_require_operand_count("CPL", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x2F;
    }
    else if (app_equals_ignore_case(mnemonic, "DAA"))
    {
        if (!app_require_operand_count("DAA", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x27;
    }
    else if (app_equals_ignore_case(mnemonic, "RLCA"))
    {
        if (!app_require_operand_count("RLCA", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x07;
    }
    else if (app_equals_ignore_case(mnemonic, "RRCA"))
    {
        if (!app_require_operand_count("RRCA", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x0F;
    }
    else if (app_equals_ignore_case(mnemonic, "RLA"))
    {
        if (!app_require_operand_count("RLA", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x17;
    }
    else if (app_equals_ignore_case(mnemonic, "RRA"))
    {
        if (!app_require_operand_count("RRA", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0x1F;
    }
    else if (app_equals_ignore_case(mnemonic, "EXX"))
    {
        if (!app_require_operand_count("EXX", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0xD9;
    }
    else if (app_equals_ignore_case(mnemonic, "LDIR"))
    {
        if (!app_require_operand_count("LDIR", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0xED;
        bytes[length++] = 0xB0;
    }
    else if (app_equals_ignore_case(mnemonic, "NEG"))
    {
        if (!app_require_operand_count("NEG", operand_count, 0, 0, error_buffer, error_buffer_size))
        {
            return false;
        }
        bytes[length++] = 0xED;
        bytes[length++] = 0x44;
    }
    else if (
        app_equals_ignore_case(mnemonic, "BIT") ||
        app_equals_ignore_case(mnemonic, "SET") ||
        app_equals_ignore_case(mnemonic, "RES"))
    {
        int bit_number;
        int register_code;
        int operation_base;
        uint8_t index_prefix;
        AssemblerValue index_displacement;

        if (!app_require_operand_count(mnemonic, operand_count, 2, 2, error_buffer, error_buffer_size) ||
            !app_parse_number(lhs, &bit_number) ||
            bit_number < 0 ||
            bit_number > 7)
        {
            snprintf(error_buffer, error_buffer_size, "%s expects a bit number from 0 to 7 and one operand.", mnemonic);
            return false;
        }
        operation_base = app_equals_ignore_case(mnemonic, "BIT")
            ? 0x40
            : (app_equals_ignore_case(mnemonic, "SET") ? 0xC0 : 0x80);
        register_code = app_parse_reg8(rhs);
        if (register_code >= 0)
        {
            bytes[length++] = 0xCB;
            bytes[length++] = (uint8_t)(operation_base + (bit_number << 3) + register_code);
        }
        else if (app_parse_indexed_operand(ctx, rhs, &index_prefix, &index_displacement))
        {
            if (ctx->pass == 2 &&
                (!index_displacement.resolved ||
                 index_displacement.value < -128 ||
                 index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", rhs);
                return false;
            }
            bytes[length++] = index_prefix;
            bytes[length++] = 0xCB;
            bytes[length++] = (uint8_t)(int8_t)index_displacement.value;
            bytes[length++] = (uint8_t)(operation_base + (bit_number << 3) + 6);
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported %s operand: %s", mnemonic, rhs);
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "RET"))
    {
        if (!app_require_operand_count("RET", operand_count, 0, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (lhs[0] == '\0')
        {
            bytes[length++] = 0xC9;
        }
        else
        {
            int cc = app_parse_condition(lhs);
            if (cc < 0)
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported RET condition: %s", lhs);
                return false;
            }
            bytes[length++] = (uint8_t)(0xC0 + (cc << 3));
        }
    }
    else if (app_equals_ignore_case(mnemonic, "RST"))
    {
        int rst_value;
        if (!app_require_operand_count("RST", operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_parse_number(lhs, &rst_value) || rst_value < 0 || rst_value > 0x38 || (rst_value & 0x07) != 0)
        {
            snprintf(error_buffer, error_buffer_size, "RST expects 00h,08h,...,38h.");
            return false;
        }
        bytes[length++] = (uint8_t)(0xC7 + rst_value);
    }
    else if (app_equals_ignore_case(mnemonic, "DJNZ"))
    {
        int disp;
        if (!app_require_operand_count("DJNZ", operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_parse_value(ctx, lhs, &value))
        {
            snprintf(error_buffer, error_buffer_size, "Invalid DJNZ target: %s", lhs);
            return false;
        }
        disp = value.value - ((int)ctx->address + 2);
        if (ctx->pass == 2 && (disp < -128 || disp > 127))
        {
            snprintf(error_buffer, error_buffer_size, "DJNZ target is out of range.");
            return false;
        }
        bytes[length++] = 0x10;
        bytes[length++] = (uint8_t)(int8_t)disp;
    }
    else if (app_equals_ignore_case(mnemonic, "JR"))
    {
        int cc = -1;
        int disp;
        if (!app_require_operand_count("JR", operand_count, 1, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (rhs[0] != '\0')
        {
            cc = app_parse_condition(lhs);
            if (cc < 0 || cc > 3)
            {
                snprintf(error_buffer, error_buffer_size, "JR only supports NZ, Z, NC, or C.");
                return false;
            }
            if (!app_parse_value(ctx, rhs, &value))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid JR target: %s", rhs);
                return false;
            }
        }
        else
        {
            if (!app_parse_value(ctx, lhs, &value))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid JR target: %s", lhs);
                return false;
            }
        }
        disp = value.value - ((int)ctx->address + 2);
        if (ctx->pass == 2 && (disp < -128 || disp > 127))
        {
            snprintf(error_buffer, error_buffer_size, "JR target is out of range.");
            return false;
        }
        bytes[length++] = (uint8_t)((cc >= 0) ? (0x20 + (cc << 3)) : 0x18);
        bytes[length++] = (uint8_t)(int8_t)disp;
    }
    else if (app_equals_ignore_case(mnemonic, "JP"))
    {
        if (!app_require_operand_count("JP", operand_count, 1, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (rhs[0] == '\0')
        {
            if (app_equals_ignore_case(lhs, "(HL)"))
            {
                bytes[length++] = 0xE9;
            }
            else if (app_equals_ignore_case(lhs, "(IX)"))
            {
                bytes[length++] = 0xDD;
                bytes[length++] = 0xE9;
            }
            else if (app_equals_ignore_case(lhs, "(IY)"))
            {
                bytes[length++] = 0xFD;
                bytes[length++] = 0xE9;
            }
            else
            {
                if (!app_parse_value(ctx, lhs, &value))
                {
                    snprintf(error_buffer, error_buffer_size, "Invalid JP target: %s", lhs);
                    return false;
                }
                if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
                {
                    snprintf(error_buffer, error_buffer_size, "Invalid JP target: %s", lhs);
                    return false;
                }
                bytes[length++] = 0xC3;
                bytes[length++] = (uint8_t)value.value;
                bytes[length++] = (uint8_t)(value.value >> 8);
            }
        }
        else
        {
            int cc = app_parse_condition(lhs);
            if (cc < 0)
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported JP condition: %s", lhs);
                return false;
            }
            if (!app_parse_value(ctx, rhs, &value))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid JP target: %s", rhs);
                return false;
            }
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid JP target: %s", rhs);
                return false;
            }
            bytes[length++] = (uint8_t)(0xC2 + (cc << 3));
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
    }
    else if (app_equals_ignore_case(mnemonic, "CALL"))
    {
        if (!app_require_operand_count("CALL", operand_count, 1, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (rhs[0] == '\0')
        {
            if (!app_parse_value(ctx, lhs, &value))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid CALL target: %s", lhs);
                return false;
            }
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid CALL target: %s", lhs);
                return false;
            }
            bytes[length++] = 0xCD;
        }
        else
        {
            int cc = app_parse_condition(lhs);
            if (cc < 0)
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported CALL condition: %s", lhs);
                return false;
            }
            if (!app_parse_value(ctx, rhs, &value))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid CALL target: %s", rhs);
                return false;
            }
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid CALL target: %s", rhs);
                return false;
            }
            bytes[length++] = (uint8_t)(0xC4 + (cc << 3));
        }
        bytes[length++] = (uint8_t)value.value;
        bytes[length++] = (uint8_t)(value.value >> 8);
    }
    else if (app_equals_ignore_case(mnemonic, "OUT"))
    {
        if (!app_require_operand_count("OUT", operand_count, 2, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (!app_equals_ignore_case(rhs, "A") || !app_parse_indirect_address(ctx, lhs, &value))
        {
            snprintf(error_buffer, error_buffer_size, "Only OUT (n),A is supported.");
            return false;
        }
        if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFF))
        {
            snprintf(error_buffer, error_buffer_size, "Only OUT (n),A is supported.");
            return false;
        }
        bytes[length++] = 0xD3;
        bytes[length++] = (uint8_t)value.value;
    }
    else if (app_equals_ignore_case(mnemonic, "IN"))
    {
        if (!app_require_operand_count("IN", operand_count, 2, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (app_equals_ignore_case(lhs, "A") && app_equals_ignore_case(rhs, "(C)"))
        {
            bytes[length++] = 0xED;
            bytes[length++] = 0x78;
        }
        else
        {
        if (!app_equals_ignore_case(lhs, "A") || !app_parse_indirect_address(ctx, rhs, &value))
        {
            snprintf(error_buffer, error_buffer_size, "Only IN A,(n) and IN A,(C) are supported.");
            return false;
        }
        if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFF))
        {
            snprintf(error_buffer, error_buffer_size, "Only IN A,(n) is supported.");
            return false;
        }
        bytes[length++] = 0xDB;
        bytes[length++] = (uint8_t)value.value;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "PUSH") || app_equals_ignore_case(mnemonic, "POP"))
    {
        int rr = app_parse_reg16_push(lhs);
        uint8_t base = app_equals_ignore_case(mnemonic, "PUSH") ? 0xC5 : 0xC1;
        if (!app_require_operand_count(mnemonic, operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (rr >= 0)
        {
            bytes[length++] = (uint8_t)(base + (rr << 4));
        }
        else if (app_equals_ignore_case(lhs, "IX"))
        {
            bytes[length++] = 0xDD;
            bytes[length++] = (uint8_t)(app_equals_ignore_case(mnemonic, "PUSH") ? 0xE5 : 0xE1);
        }
        else if (app_equals_ignore_case(lhs, "IY"))
        {
            bytes[length++] = 0xFD;
            bytes[length++] = (uint8_t)(app_equals_ignore_case(mnemonic, "PUSH") ? 0xE5 : 0xE1);
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported register for %s: %s", mnemonic, lhs);
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "INC") || app_equals_ignore_case(mnemonic, "DEC"))
    {
        uint8_t op8 = app_equals_ignore_case(mnemonic, "INC") ? 0x04 : 0x05;
        uint8_t op16 = app_equals_ignore_case(mnemonic, "INC") ? 0x03 : 0x0B;
        uint8_t index_prefix;
        AssemblerValue index_displacement;
        int r = app_parse_reg8(lhs);
        int rr = app_parse_reg16(lhs);
        if (!app_require_operand_count(mnemonic, operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (r >= 0)
        {
            bytes[length++] = (uint8_t)(op8 + (r << 3));
        }
        else if (rr >= 0)
        {
            bytes[length++] = (uint8_t)(op16 + (rr << 4));
        }
        else if (app_equals_ignore_case(lhs, "IX"))
        {
            bytes[length++] = 0xDD;
            bytes[length++] = app_equals_ignore_case(mnemonic, "INC") ? 0x23 : 0x2B;
        }
        else if (app_equals_ignore_case(lhs, "IY"))
        {
            bytes[length++] = 0xFD;
            bytes[length++] = app_equals_ignore_case(mnemonic, "INC") ? 0x23 : 0x2B;
        }
        else if (app_parse_indexed_operand(ctx, lhs, &index_prefix, &index_displacement))
        {
            if (ctx->pass == 2 &&
                (!index_displacement.resolved ||
                 index_displacement.value < -128 ||
                 index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", lhs);
                return false;
            }
            bytes[length++] = index_prefix;
            bytes[length++] = app_equals_ignore_case(mnemonic, "INC") ? 0x34 : 0x35;
            bytes[length++] = (uint8_t)(int8_t)index_displacement.value;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported %s operand: %s", mnemonic, lhs);
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "EX"))
    {
        if (!app_require_operand_count("EX", operand_count, 2, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (app_equals_ignore_case(lhs, "DE") && app_equals_ignore_case(rhs, "HL"))
        {
            bytes[length++] = 0xEB;
        }
        else if (app_equals_ignore_case(lhs, "AF") && app_equals_ignore_case(rhs, "AF'"))
        {
            bytes[length++] = 0x08;
        }
        else if (app_equals_ignore_case(lhs, "(SP)") && app_equals_ignore_case(rhs, "HL"))
        {
            bytes[length++] = 0xE3;
        }
        else if (app_equals_ignore_case(lhs, "(SP)") && app_equals_ignore_case(rhs, "IX"))
        {
            bytes[length++] = 0xDD;
            bytes[length++] = 0xE3;
        }
        else if (app_equals_ignore_case(lhs, "(SP)") && app_equals_ignore_case(rhs, "IY"))
        {
            bytes[length++] = 0xFD;
            bytes[length++] = 0xE3;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported EX form.");
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "ADC"))
    {
        int source_register = app_parse_reg8(rhs);
        uint8_t index_prefix;
        AssemblerValue index_displacement;

        if (!app_require_operand_count("ADC", operand_count, 2, 2, error_buffer, error_buffer_size) ||
            !app_equals_ignore_case(lhs, "A"))
        {
            snprintf(error_buffer, error_buffer_size, "Only ADC A,r, ADC A,(IX/IY+d), and ADC A,n are supported.");
            return false;
        }
        if (source_register >= 0)
        {
            bytes[length++] = (uint8_t)(0x88 + source_register);
        }
        else if (app_parse_indexed_operand(ctx, rhs, &index_prefix, &index_displacement))
        {
            if (ctx->pass == 2 &&
                (!index_displacement.resolved ||
                 index_displacement.value < -128 ||
                 index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", rhs);
                return false;
            }
            bytes[length++] = index_prefix;
            bytes[length++] = 0x8E;
            bytes[length++] = (uint8_t)(int8_t)index_displacement.value;
        }
        else if (app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (!value.resolved || value.value < -128 || value.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Invalid ADC value: %s", rhs);
                return false;
            }
            bytes[length++] = 0xCE;
            bytes[length++] = (uint8_t)value.value;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported ADC operand: %s", rhs);
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "ADD"))
    {
        int rr = app_parse_reg16(rhs);
        int ix_rr = app_parse_index_reg16(rhs, "IX");
        int iy_rr = app_parse_index_reg16(rhs, "IY");
        int r = app_parse_reg8(rhs);
        uint8_t index_prefix;
        AssemblerValue index_displacement;
        if (!app_require_operand_count("ADD", operand_count, 2, 2, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (app_equals_ignore_case(lhs, "HL") && rr >= 0)
        {
            bytes[length++] = (uint8_t)(0x09 + (rr << 4));
        }
        else if (app_equals_ignore_case(lhs, "IX") && ix_rr >= 0)
        {
            bytes[length++] = 0xDD;
            bytes[length++] = (uint8_t)(0x09 + (ix_rr << 4));
        }
        else if (app_equals_ignore_case(lhs, "IY") && iy_rr >= 0)
        {
            bytes[length++] = 0xFD;
            bytes[length++] = (uint8_t)(0x09 + (iy_rr << 4));
        }
        else if (app_equals_ignore_case(lhs, "A") && r >= 0)
        {
            bytes[length++] = (uint8_t)(0x80 + r);
        }
        else if (
            app_equals_ignore_case(lhs, "A") &&
            app_parse_indexed_operand(ctx, rhs, &index_prefix, &index_displacement))
        {
            if (ctx->pass == 2 &&
                (!index_displacement.resolved ||
                 index_displacement.value < -128 ||
                 index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", rhs);
                return false;
            }
            bytes[length++] = index_prefix;
            bytes[length++] = 0x86;
            bytes[length++] = (uint8_t)(int8_t)index_displacement.value;
        }
        else if (app_equals_ignore_case(lhs, "A") && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -128 || value.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported ADD form.");
                return false;
            }
            bytes[length++] = 0xC6;
            bytes[length++] = (uint8_t)value.value;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported ADD form.");
            return false;
        }
    }
    else if (
        app_equals_ignore_case(mnemonic, "SUB") ||
        app_equals_ignore_case(mnemonic, "AND") ||
        app_equals_ignore_case(mnemonic, "OR") ||
        app_equals_ignore_case(mnemonic, "XOR") ||
        app_equals_ignore_case(mnemonic, "CP"))
    {
        uint8_t reg_base;
        uint8_t imm_base;
        uint8_t index_prefix;
        AssemblerValue index_displacement;
        int r = app_parse_reg8(lhs);

        if (app_equals_ignore_case(mnemonic, "SUB"))
        {
            reg_base = 0x90;
            imm_base = 0xD6;
        }
        else if (app_equals_ignore_case(mnemonic, "AND"))
        {
            reg_base = 0xA0;
            imm_base = 0xE6;
        }
        else if (app_equals_ignore_case(mnemonic, "XOR"))
        {
            reg_base = 0xA8;
            imm_base = 0xEE;
        }
        else if (app_equals_ignore_case(mnemonic, "OR"))
        {
            reg_base = 0xB0;
            imm_base = 0xF6;
        }
        else
        {
            reg_base = 0xB8;
            imm_base = 0xFE;
        }

        if (!app_require_operand_count(mnemonic, operand_count, 1, 1, error_buffer, error_buffer_size))
        {
            return false;
        }
        if (r >= 0)
        {
            bytes[length++] = (uint8_t)(reg_base + r);
        }
        else if (app_parse_indexed_operand(ctx, lhs, &index_prefix, &index_displacement))
        {
            if (ctx->pass == 2 &&
                (!index_displacement.resolved ||
                 index_displacement.value < -128 ||
                 index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", lhs);
                return false;
            }
            bytes[length++] = index_prefix;
            bytes[length++] = (uint8_t)(reg_base + 6);
            bytes[length++] = (uint8_t)(int8_t)index_displacement.value;
        }
        else if (app_parse_value(ctx, lhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -128 || value.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported %s operand: %s", mnemonic, lhs);
                return false;
            }
            bytes[length++] = imm_base;
            bytes[length++] = (uint8_t)value.value;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported %s operand: %s", mnemonic, lhs);
            return false;
        }
    }
    else if (app_equals_ignore_case(mnemonic, "LD"))
    {
        int rr = app_parse_reg16(lhs);
        int dst8 = app_parse_reg8(lhs);
        int src8 = app_parse_reg8(rhs);
        uint8_t source_index_prefix;
        uint8_t destination_index_prefix;
        AssemblerValue source_index_displacement;
        AssemblerValue destination_index_displacement;
        bool source_is_indexed = app_parse_indexed_operand(
            ctx,
            rhs,
            &source_index_prefix,
            &source_index_displacement);
        bool destination_is_indexed = app_parse_indexed_operand(
            ctx,
            lhs,
            &destination_index_prefix,
            &destination_index_displacement);
        if (!app_require_operand_count("LD", operand_count, 2, 2, error_buffer, error_buffer_size))
        {
            return false;
        }

        /* Register sources must be matched before the immediate form, or a
           register name parses as an unresolved forward reference in pass 1. */
        if (app_equals_ignore_case(lhs, "SP") && app_equals_ignore_case(rhs, "HL"))
        {
            bytes[length++] = 0xF9;
        }
        else if (app_equals_ignore_case(lhs, "SP") && app_equals_ignore_case(rhs, "IX"))
        {
            bytes[length++] = 0xDD;
            bytes[length++] = 0xF9;
        }
        else if (app_equals_ignore_case(lhs, "SP") && app_equals_ignore_case(rhs, "IY"))
        {
            bytes[length++] = 0xFD;
            bytes[length++] = 0xF9;
        }
        else if (rr >= 0 && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -32768 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = (uint8_t)(0x01 + (rr << 4));
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "IX") && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -32768 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xDD;
            bytes[length++] = 0x21;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "IY") && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -32768 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xFD;
            bytes[length++] = 0x21;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (dst8 >= 0 && dst8 != 6 && source_is_indexed)
        {
            if (ctx->pass == 2 &&
                (!source_index_displacement.resolved ||
                 source_index_displacement.value < -128 ||
                 source_index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", rhs);
                return false;
            }
            bytes[length++] = source_index_prefix;
            bytes[length++] = (uint8_t)(0x46 + (dst8 << 3));
            bytes[length++] = (uint8_t)(int8_t)source_index_displacement.value;
        }
        else if (destination_is_indexed && src8 >= 0 && src8 != 6)
        {
            if (ctx->pass == 2 &&
                (!destination_index_displacement.resolved ||
                 destination_index_displacement.value < -128 ||
                 destination_index_displacement.value > 127))
            {
                snprintf(error_buffer, error_buffer_size, "Indexed displacement is out of range: %s", lhs);
                return false;
            }
            bytes[length++] = destination_index_prefix;
            bytes[length++] = (uint8_t)(0x70 + src8);
            bytes[length++] = (uint8_t)(int8_t)destination_index_displacement.value;
        }
        else if (destination_is_indexed && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 &&
                (!destination_index_displacement.resolved ||
                 destination_index_displacement.value < -128 ||
                 destination_index_displacement.value > 127 ||
                 !value.resolved ||
                 value.value < -128 ||
                 value.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = destination_index_prefix;
            bytes[length++] = 0x36;
            bytes[length++] = (uint8_t)(int8_t)destination_index_displacement.value;
            bytes[length++] = (uint8_t)value.value;
        }
        else if (app_equals_ignore_case(lhs, "A") && app_equals_ignore_case(rhs, "R"))
        {
            bytes[length++] = 0xED;
            bytes[length++] = 0x5F;
        }
        else if (app_parse_indirect_address(ctx, lhs, &value) && app_equals_ignore_case(rhs, "A"))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0x32;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "A") && app_parse_indirect_address(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0x3A;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_parse_indirect_address(ctx, lhs, &value) && app_equals_ignore_case(rhs, "HL"))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0x22;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "HL") && app_parse_indirect_address(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0x2A;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_parse_indirect_address(ctx, lhs, &value) && app_equals_ignore_case(rhs, "IX"))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xDD;
            bytes[length++] = 0x22;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "IX") && app_parse_indirect_address(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xDD;
            bytes[length++] = 0x2A;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_parse_indirect_address(ctx, lhs, &value) && app_equals_ignore_case(rhs, "IY"))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xFD;
            bytes[length++] = 0x22;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "IY") && app_parse_indirect_address(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xFD;
            bytes[length++] = 0x2A;
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_parse_indirect_address(ctx, lhs, &value) && app_parse_reg16(rhs) >= 0)
        {
            /* LD (nn),BC/DE/SP use the ED-prefixed forms; HL is handled above. */
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xED;
            bytes[length++] = (uint8_t)(0x43 + (app_parse_reg16(rhs) << 4));
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (rr >= 0 && app_parse_indirect_address(ctx, rhs, &value))
        {
            /* LD BC/DE/SP,(nn) */
            if (ctx->pass == 2 && (value.value < 0 || value.value > 0xFFFF))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = 0xED;
            bytes[length++] = (uint8_t)(0x4B + (rr << 4));
            bytes[length++] = (uint8_t)value.value;
            bytes[length++] = (uint8_t)(value.value >> 8);
        }
        else if (app_equals_ignore_case(lhs, "(BC)") && app_equals_ignore_case(rhs, "A"))
        {
            bytes[length++] = 0x02;
        }
        else if (app_equals_ignore_case(lhs, "(DE)") && app_equals_ignore_case(rhs, "A"))
        {
            bytes[length++] = 0x12;
        }
        else if (app_equals_ignore_case(lhs, "A") && app_equals_ignore_case(rhs, "(BC)"))
        {
            bytes[length++] = 0x0A;
        }
        else if (app_equals_ignore_case(lhs, "A") && app_equals_ignore_case(rhs, "(DE)"))
        {
            bytes[length++] = 0x1A;
        }
        else if (dst8 == 6 && src8 == 6)
        {
            /* 76h is HALT, not a memory-to-memory load. */
            snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
            return false;
        }
        else if (dst8 >= 0 && src8 >= 0)
        {
            bytes[length++] = (uint8_t)(0x40 + (dst8 << 3) + src8);
        }
        else if (dst8 >= 0 && app_parse_value(ctx, rhs, &value))
        {
            if (ctx->pass == 2 && (value.value < -128 || value.value > 255))
            {
                snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
                return false;
            }
            bytes[length++] = (uint8_t)(0x06 + (dst8 << 3));
            bytes[length++] = (uint8_t)value.value;
        }
        else
        {
            snprintf(error_buffer, error_buffer_size, "Unsupported LD form: %s,%s", lhs, rhs);
            return false;
        }
    }
    else
    {
        snprintf(error_buffer, error_buffer_size, "Unsupported mnemonic: %s", mnemonic);
        return false;
    }

    if (!app_assemble_write_bytes(ctx, bytes, length, error_buffer, error_buffer_size))
    {
        return false;
    }
    ctx->total_written += length;
    return true;
}

/* Assembles a block of source text line by line and reports the first error
   with its line number so the small UI remains practical to use. */
static bool app_assemble_source(
    AppState *app,
    uint16_t start_address,
    const AssemblerPreparedSource *source,
    bool write_to_machine,
    AssemblerBinaryOutput *output,
    char *status_buffer,
    size_t status_buffer_size)
{
    AssemblerContext ctx;
    char *mutable_source;
    char *line;
    char *cursor;
    size_t line_number;
    bool success;

    memset(&ctx, 0, sizeof(ctx));
    ctx.start_address = start_address;
    ctx.address = start_address;
    ctx.pass = 1;
    ctx.write_to_machine = false;
    ctx.output = NULL;

    mutable_source = _strdup(source->text);
    if (mutable_source == NULL)
    {
        snprintf(status_buffer, status_buffer_size, "Out of memory.");
        return false;
    }

    success = true;
    line_number = 0;
    cursor = mutable_source;
    while (cursor != NULL && *cursor != '\0')
    {
        char *line_end = strchr(cursor, '\n');
        line = cursor;
        if (line_end != NULL)
        {
            *line_end = '\0';
            cursor = line_end + 1;
        }
        else
        {
            cursor = NULL;
        }
        size_t line_length = strlen(line);
        if (line_length > 0 && line[line_length - 1] == '\r')
        {
            line[line_length - 1] = '\0';
        }
        line_number++;
        if (!app_assemble_line(
                &ctx,
                line,
                line_number <= source->line_count ? &source->locations[line_number - 1] : NULL,
                status_buffer,
                status_buffer_size))
        {
            char final_error[512];
            app_assembler_format_location_error(
                line_number <= source->line_count ? &source->locations[line_number - 1] : NULL,
                line_number,
                status_buffer,
                final_error,
                sizeof(final_error));
            snprintf(status_buffer, status_buffer_size, "%s", final_error);
            success = false;
            break;
        }
    }
    free(mutable_source);

    if (!success)
    {
        return false;
    }

    ctx.address = start_address;
    ctx.address_exhausted = false;
    ctx.total_written = 0;
    ctx.pass = 2;
    ctx.write_to_machine = write_to_machine;
    ctx.output = output;
    if (output != NULL)
    {
        free(output->bytes);
        memset(output, 0, sizeof(*output));
    }

    mutable_source = _strdup(source->text);
    if (mutable_source == NULL)
    {
        snprintf(status_buffer, status_buffer_size, "Out of memory.");
        return false;
    }

    line_number = 0;
    cursor = mutable_source;
    while (cursor != NULL && *cursor != '\0')
    {
        char *line_end = strchr(cursor, '\n');
        line = cursor;
        if (line_end != NULL)
        {
            *line_end = '\0';
            cursor = line_end + 1;
        }
        else
        {
            cursor = NULL;
        }
        {
            size_t line_length = strlen(line);
            if (line_length > 0 && line[line_length - 1] == '\r')
            {
                line[line_length - 1] = '\0';
            }
        }
        line_number++;
        if (!app_assemble_line(
                &ctx,
                line,
                line_number <= source->line_count ? &source->locations[line_number - 1] : NULL,
                status_buffer,
                status_buffer_size))
        {
            char final_error[512];
            app_assembler_format_location_error(
                line_number <= source->line_count ? &source->locations[line_number - 1] : NULL,
                line_number,
                status_buffer,
                final_error,
                sizeof(final_error));
            snprintf(status_buffer, status_buffer_size, "%s", final_error);
            free(mutable_source);
            free(ctx.writes);
            return false;
        }
    }
    free(mutable_source);

    /* Commit in source order, including overlapping ORG and MMU aliases. */
    if (write_to_machine)
    {
        for (size_t i = 0; i < ctx.write_count; ++i)
        {
            const AssemblerWrite write = ctx.writes[i];
            if (app->machine_kind == APP_MACHINE_NEXT)
            {
                next_machine_write_memory(&app->next, write.address, write.value);
            }
            else
            {
                mem_wr(&app->spec.machine.mem, write.address, write.value);
            }
        }
    }
    free(ctx.writes);

    snprintf(
        status_buffer,
        status_buffer_size,
        "Assembled %zu byte%s with %zu label%s and %zu constant%s to RAM starting at %04Xh. Next address: %04Xh.",
        ctx.total_written,
        ctx.total_written == 1 ? "" : "s",
        ctx.label_count,
        ctx.label_count == 1 ? "" : "s",
        ctx.constant_count,
        ctx.constant_count == 1 ? "" : "s",
        start_address,
        ctx.address);
    return true;
}

/* Releases any heap storage captured from one assembly pass. */
static void app_assembler_free_binary_output(AssemblerBinaryOutput *output)
{
    if (output == NULL)
    {
        return;
    }
    free(output->bytes);
    memset(output, 0, sizeof(*output));
}

/* Builds a 10-character Spectrum tape header name from a destination path. */
static void app_assembler_build_tap_name(const char *path, char out_name[11])
{
    const char *base = path;
    const char *slash;
    const char *dot;

    memset(out_name, ' ', 10);
    out_name[10] = '\0';
    if (path == NULL || path[0] == '\0')
    {
        memcpy(out_name, "PROGRAM   ", 10);
        return;
    }

    slash = strrchr(path, '\\');
    if (slash != NULL && slash[1] != '\0')
    {
        base = slash + 1;
    }
    dot = strrchr(base, '.');
    if (dot == NULL)
    {
        dot = base + strlen(base);
    }

    for (size_t i = 0; i < 10 && base + i < dot && base[i] != '\0'; ++i)
    {
        unsigned char ch = (unsigned char)base[i];
        out_name[i] = (char)((ch >= 32 && ch <= 126) ? toupper(ch) : '_');
    }
}

/* Encodes one Spectrum TAP block, including its length prefix and XOR
   checksum byte. The caller provides payload_length + 3 bytes. */
static size_t app_assembler_encode_tap_block(
    uint8_t *destination,
    const uint8_t *payload,
    size_t payload_length)
{
    uint8_t checksum = 0;
    const uint16_t block_length = (uint16_t)(payload_length + 1u);

    destination[0] = (uint8_t)(block_length & 0xFFu);
    destination[1] = (uint8_t)(block_length >> 8);
    for (size_t i = 0; i < payload_length; ++i)
    {
        checksum ^= payload[i];
        destination[i + 2u] = payload[i];
    }
    destination[payload_length + 2u] = checksum;
    return payload_length + 3u;
}

/* Writes one standard Spectrum CODE file as a two-block TAP image. */
static bool app_assembler_write_tap_file(
    const char *path,
    uint16_t load_address,
    const uint8_t *data,
    size_t length,
    char *error_buffer,
    size_t error_buffer_size)
{
    uint8_t header[18];
    uint8_t *block_data;
    uint8_t *tap_data;
    size_t tap_size;
    size_t offset;
    FileWriteChunk chunk;
    char tape_name[11];
    bool ok;

    if (length == 0 || length > 0xFFFDu)
    {
        snprintf(error_buffer, error_buffer_size, "TAP export requires 1-65533 assembled bytes.");
        return false;
    }

    app_assembler_build_tap_name(path, tape_name);
    memset(header, 0, sizeof(header));
    header[0] = 0x00;
    header[1] = 0x03;
    memcpy(&header[2], tape_name, 10);
    header[12] = (uint8_t)(length & 0xFF);
    header[13] = (uint8_t)((length >> 8) & 0xFF);
    header[14] = (uint8_t)(load_address & 0xFF);
    header[15] = (uint8_t)((load_address >> 8) & 0xFF);
    header[16] = 0x00;
    header[17] = 0x80;

    block_data = (uint8_t *)malloc(length + 1);
    if (block_data == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }
    block_data[0] = 0xFF;
    memcpy(block_data + 1, data, length);

    tap_size = length + 25u;
    tap_data = (uint8_t *)malloc(tap_size);
    if (tap_data == NULL)
    {
        free(block_data);
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }
    offset = app_assembler_encode_tap_block(tap_data, header, sizeof(header));
    offset += app_assembler_encode_tap_block(
        tap_data + offset, block_data, length + 1u);
    free(block_data);

    chunk.data = tap_data;
    chunk.size = offset;
    ok = file_write_atomic(
        path, &chunk, 1, "TAP file", error_buffer, error_buffer_size);
    free(tap_data);
    return ok;
}

/* Seeds the assembler with the current PC and a brief syntax reminder. */

static bool app_assembler_format_source_text(const char *source, char **formatted_output)
{
    size_t source_length;
    size_t capacity;
    size_t used = 0;
    char *formatted;
    const char *cursor;

    if (source == NULL || formatted_output == NULL)
    {
        return false;
    }

    source_length = strlen(source);
    capacity = source_length + (source_length / 2) + 64;
    formatted = (char *)malloc(capacity);
    if (formatted == NULL)
    {
        return false;
    }

    cursor = source;
    while (*cursor != '\0')
    {
        const char *line_start = cursor;
        const char *line_end = cursor;
        const char *trimmed_start;
        const char *trimmed_end;
        const char *body_start;
        const char *body_end;
        const char *label_end;
        const char *next_cursor;
        bool has_crlf = false;
        bool is_blank;
        bool has_label = false;
        char label[64];

        while (*line_end != '\0' && *line_end != '\r' && *line_end != '\n')
        {
            line_end++;
        }
        next_cursor = line_end;
        if (*next_cursor == '\r')
        {
            has_crlf = true;
            next_cursor++;
        }
        if (*next_cursor == '\n')
        {
            has_crlf = true;
            next_cursor++;
        }

        trimmed_start = line_start;
        while (trimmed_start < line_end && isspace((unsigned char)*trimmed_start))
        {
            trimmed_start++;
        }
        trimmed_end = line_end;
        while (trimmed_end > trimmed_start && isspace((unsigned char)trimmed_end[-1]))
        {
            trimmed_end--;
        }
        is_blank = trimmed_start == trimmed_end;

        if (!is_blank)
        {
            body_start = trimmed_start;
            body_end = trimmed_end;
            label_end = trimmed_start;
            while (app_parse_leading_label((char **)&body_start, label, sizeof(label)))
            {
                has_label = true;
                label_end = body_start;
                while (body_start < body_end && isspace((unsigned char)*body_start))
                {
                    body_start++;
                }
                if (body_start >= body_end)
                {
                    break;
                }
            }

            if (has_label)
            {
                size_t line_length = (size_t)(trimmed_end - trimmed_start);
                if (used + line_length + 7 >= capacity)
                {
                    char *resized;
                    capacity = capacity + line_length + 256;
                    resized = (char *)realloc(formatted, capacity);
                    if (resized == NULL)
                    {
                        free(formatted);
                        return false;
                    }
                    formatted = resized;
                }
                memcpy(formatted + used, trimmed_start, (size_t)(label_end - trimmed_start));
                used += (size_t)(label_end - trimmed_start);
                if (body_start < body_end)
                {
                    const char *comment_start = app_find_comment_start(body_start, body_end);
                    const char *code_end = comment_start != NULL ? comment_start : body_end;

                    while (code_end > body_start && isspace((unsigned char)code_end[-1]))
                    {
                        code_end--;
                    }
                    formatted[used++] = '\r';
                    formatted[used++] = '\n';
                    if (comment_start == NULL || comment_start > body_start)
                    {
                        formatted[used++] = '\t';
                    }
                    if (code_end > body_start)
                    {
                        memcpy(formatted + used, body_start, (size_t)(code_end - body_start));
                        used += (size_t)(code_end - body_start);
                    }
                    if (comment_start != NULL)
                    {
                        if (code_end > body_start)
                        {
                            formatted[used++] = '\t';
                        }
                        if (!app_append_formatted_comment(&formatted, &capacity, &used, comment_start, body_end))
                        {
                            free(formatted);
                            return false;
                        }
                    }
                }
            }
            else
            {
                size_t line_length = (size_t)(trimmed_end - trimmed_start);
                const char *comment_start = app_find_comment_start(trimmed_start, trimmed_end);
                const char *code_end = comment_start != NULL ? comment_start : trimmed_end;

                while (code_end > trimmed_start && isspace((unsigned char)code_end[-1]))
                {
                    code_end--;
                }
                if (used + line_length + 5 >= capacity)
                {
                    char *resized;
                    capacity = capacity + line_length + 256;
                    resized = (char *)realloc(formatted, capacity);
                    if (resized == NULL)
                    {
                        free(formatted);
                        return false;
                    }
                    formatted = resized;
                }
                if (comment_start == NULL || comment_start > trimmed_start)
                {
                    formatted[used++] = '\t';
                }
                if (code_end > trimmed_start)
                {
                    memcpy(formatted + used, trimmed_start, (size_t)(code_end - trimmed_start));
                    used += (size_t)(code_end - trimmed_start);
                }
                if (comment_start != NULL)
                {
                    if (code_end > trimmed_start)
                    {
                        formatted[used++] = '\t';
                    }
                    if (!app_append_formatted_comment(&formatted, &capacity, &used, comment_start, trimmed_end))
                    {
                        free(formatted);
                        return false;
                    }
                }
            }
        }

        if (has_crlf)
        {
            if (used + 2 >= capacity)
            {
                char *resized;
                capacity += 256;
                resized = (char *)realloc(formatted, capacity);
                if (resized == NULL)
                {
                    free(formatted);
                    return false;
                }
                formatted = resized;
            }
            formatted[used++] = '\r';
            formatted[used++] = '\n';
        }

        cursor = next_cursor;
    }

    if (used + 1 >= capacity)
    {
        char *resized;
        capacity += 1;
        resized = (char *)realloc(formatted, capacity);
        if (resized == NULL)
        {
            free(formatted);
            return false;
        }
        formatted = resized;
    }
    formatted[used] = '\0';
    *formatted_output = formatted;
    return true;
}

static bool app_assembler_uppercase_source_text(const char *source, char **uppercase_output)
{
    size_t source_length;
    char *uppercase_text;
    bool in_single = false;
    bool in_double = false;
    bool in_comment = false;

    if (source == NULL || uppercase_output == NULL)
    {
        return false;
    }

    source_length = strlen(source);
    uppercase_text = (char *)malloc(source_length + 1);
    if (uppercase_text == NULL)
    {
        return false;
    }

    for (size_t i = 0; i < source_length; ++i)
    {
        const char ch = source[i];

        if (in_comment)
        {
            uppercase_text[i] = ch;
        }
        else if (ch == '\'' && !in_double)
        {
            if (in_single || !app_is_af_shadow_apostrophe(source, source + i))
            {
                in_single = !in_single;
            }
            uppercase_text[i] = ch;
        }
        else if (ch == '"' && !in_single)
        {
            in_double = !in_double;
            uppercase_text[i] = ch;
        }
        else if (ch == ';' && !in_single && !in_double)
        {
            in_comment = true;
            uppercase_text[i] = ch;
        }
        else if (!in_single && !in_double)
        {
            uppercase_text[i] = (char)toupper((unsigned char)ch);
        }
        else
        {
            uppercase_text[i] = ch;
        }

        if (ch == '\n' || ch == '\r')
        {
            in_comment = false;
        }
    }

    uppercase_text[source_length] = '\0';
    *uppercase_output = uppercase_text;
    return true;
}

static bool app_file_exists(const char *path)
{
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

/* Joins two path fragments with a single backslash and reports whether the
   resulting string fit inside the caller-provided output buffer. */
static bool app_join_path(char *out, size_t out_size, const char *left, const char *right)
{
    int written = snprintf(out, out_size, "%s\\%s", left, right);
    return written > 0 && (size_t)written < out_size;
}

/* Mutates a path string in place so it becomes its parent directory and
   returns false if there is no directory separator to trim. */
static bool app_parent_dir(char *path)
{
    char *slash = strrchr(path, '\\');
    if (slash == NULL)
    {
        return false;
    }
    *slash = '\0';
    return true;
}

/* Releases any heap storage attached to a prepared assembler source bundle. */
static void app_assembler_free_prepared_source(AssemblerPreparedSource *prepared)
{
    if (prepared == NULL)
    {
        return;
    }
    free(prepared->text);
    free(prepared->locations);
    memset(prepared, 0, sizeof(*prepared));
}

/* Returns true when the supplied path is already absolute on Windows. */
static bool app_path_is_absolute(const char *path)
{
    if (path == NULL || path[0] == '\0')
    {
        return false;
    }
    if (path[0] == '\\' || path[0] == '/')
    {
        return true;
    }
    return isalpha((unsigned char)path[0]) && path[1] == ':';
}

/* Converts a raw file operand into a plain path, accepting either quoted or
   unquoted forms so directives such as `INCLUDE file.asm` and
   `INCBIN "data.bin"` both work. */
static bool app_assembler_extract_path_operand(
    const char *directive_name,
    const char *operand,
    char *out_path,
    size_t out_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    char token[512];
    char *trimmed;
    size_t length;

    snprintf(token, sizeof(token), "%s", operand);
    trimmed = app_trim_inplace(token);
    if (trimmed != token)
    {
        memmove(token, trimmed, strlen(trimmed) + 1);
    }
    length = strlen(token);
    if (length == 0)
    {
        snprintf(error_buffer, error_buffer_size, "%s expects a file path.", directive_name);
        return false;
    }
    if ((token[0] == '"' || token[0] == '\'') && length >= 2 && token[length - 1] == token[0])
    {
        token[length - 1] = '\0';
        memmove(token, token + 1, strlen(token));
    }
    if (token[0] == '\0')
    {
        snprintf(error_buffer, error_buffer_size, "%s expects a file path.", directive_name);
        return false;
    }
    snprintf(out_path, out_size, "%s", token);
    return true;
}

/* Resolves a directive file path relative to the file that referenced it when
   one is available, otherwise against the current process working directory. */
static bool app_assembler_resolve_source_path(
    const char *including_path,
    const char *operand,
    const char *directive_name,
    char *out_path,
    size_t out_size,
    char *error_buffer,
    size_t error_buffer_size)
{
    char relative_path[MAX_PATH];
    char candidate[MAX_PATH];
    DWORD resolved_length;

    if (!app_assembler_extract_path_operand(
            directive_name,
            operand,
            relative_path,
            sizeof(relative_path),
            error_buffer,
            error_buffer_size))
    {
        return false;
    }

    if (app_path_is_absolute(relative_path))
    {
        snprintf(candidate, sizeof(candidate), "%s", relative_path);
    }
    else if (including_path != NULL && including_path[0] != '\0')
    {
        char parent[MAX_PATH];
        snprintf(parent, sizeof(parent), "%s", including_path);
        if (!app_parent_dir(parent) || !app_join_path(candidate, sizeof(candidate), parent, relative_path))
        {
            snprintf(error_buffer, error_buffer_size, "%s path is too long: %s", directive_name, relative_path);
            return false;
        }
    }
    else
    {
        snprintf(candidate, sizeof(candidate), "%s", relative_path);
    }

    resolved_length = GetFullPathNameA(candidate, (DWORD)out_size, out_path, NULL);
    if (resolved_length == 0 || resolved_length >= out_size)
    {
        snprintf(error_buffer, error_buffer_size, "Could not resolve %s path: %s", directive_name, relative_path);
        return false;
    }
    if (!app_file_exists(out_path))
    {
        snprintf(error_buffer, error_buffer_size, "%s file not found: %s", directive_name, out_path);
        return false;
    }
    return true;
}

/* Reads a text file and normalizes all line endings to bare LF characters so
   assembler line handling works consistently across source files. */
static bool app_read_text_file_normalized(
    const char *path,
    char **out_text,
    char *error_buffer,
    size_t error_buffer_size)
{
    FILE *file;
    long file_size;
    char *raw_data;
    char *normalized;
    size_t normalized_length = 0;

    *out_text = NULL;
    file = fopen(path, "rb");
    if (file == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Could not open include file: %s", path);
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not read include file: %s", path);
        return false;
    }
    file_size = ftell(file);
    if (file_size < 0)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Could not read include file: %s", path);
        return false;
    }
    rewind(file);

    raw_data = (char *)malloc((size_t)file_size + 1);
    if (raw_data == NULL)
    {
        fclose(file);
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }
    if (file_size > 0 && fread(raw_data, 1, (size_t)file_size, file) != (size_t)file_size)
    {
        fclose(file);
        free(raw_data);
        snprintf(error_buffer, error_buffer_size, "Could not read include file: %s", path);
        return false;
    }
    fclose(file);
    raw_data[file_size] = '\0';

    normalized = (char *)malloc((size_t)file_size + 1);
    if (normalized == NULL)
    {
        free(raw_data);
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }

    for (long i = 0; i < file_size; ++i)
    {
        unsigned char ch = (unsigned char)raw_data[i];
        if (ch == '\r')
        {
            if (i + 1 < file_size && raw_data[i + 1] == '\n')
            {
                i++;
            }
            normalized[normalized_length++] = '\n';
        }
        else
        {
            normalized[normalized_length++] = (char)ch;
        }
    }
    normalized[normalized_length] = '\0';

    if (normalized_length >= 3 &&
        (unsigned char)normalized[0] == 0xEF &&
        (unsigned char)normalized[1] == 0xBB &&
        (unsigned char)normalized[2] == 0xBF)
    {
        memmove(normalized, normalized + 3, normalized_length - 2);
    }

    free(raw_data);
    *out_text = normalized;
    return true;
}

/* Extends the prepared-source buffers and records one logical source line plus
   its originating file and line number. */
static bool app_assembler_append_prepared_line(
    AssemblerPreparedSource *prepared,
    const char *line,
    const char *source_path,
    size_t source_line,
    char *error_buffer,
    size_t error_buffer_size)
{
    size_t line_length = strlen(line);

    if (prepared->text_length + line_length + 2 > prepared->text_capacity)
    {
        size_t new_capacity = prepared->text_capacity == 0 ? 1024 : prepared->text_capacity * 2;
        while (new_capacity < prepared->text_length + line_length + 2)
        {
            new_capacity *= 2;
        }
        char *new_text = (char *)realloc(prepared->text, new_capacity);
        if (new_text == NULL)
        {
            snprintf(error_buffer, error_buffer_size, "Out of memory.");
            return false;
        }
        prepared->text = new_text;
        prepared->text_capacity = new_capacity;
    }
    if (prepared->line_count + 1 > prepared->line_capacity)
    {
        size_t new_capacity = prepared->line_capacity == 0 ? 64 : prepared->line_capacity * 2;
        AssemblerSourceLocation *new_locations =
            (AssemblerSourceLocation *)realloc(prepared->locations, new_capacity * sizeof(AssemblerSourceLocation));
        if (new_locations == NULL)
        {
            snprintf(error_buffer, error_buffer_size, "Out of memory.");
            return false;
        }
        prepared->locations = new_locations;
        prepared->line_capacity = new_capacity;
    }

    memcpy(prepared->text + prepared->text_length, line, line_length);
    prepared->text_length += line_length;
    prepared->text[prepared->text_length++] = '\n';
    prepared->text[prepared->text_length] = '\0';

    prepared->locations[prepared->line_count].path[0] = '\0';
    if (source_path != NULL)
    {
        snprintf(prepared->locations[prepared->line_count].path, MAX_PATH, "%s", source_path);
    }
    prepared->locations[prepared->line_count].line_number = source_line;
    prepared->line_count++;
    return true;
}

/* Formats assembler diagnostics with file-and-line context when expanded
   source originated from one or more INCLUDEd files. */
static void app_assembler_format_location_error(
    const AssemblerSourceLocation *location,
    size_t fallback_line,
    const char *message,
    char *out_error,
    size_t out_error_size)
{
    size_t line_number = fallback_line;

    if (location != NULL && location->line_number != 0)
    {
        line_number = location->line_number;
    }
    if (location != NULL && location->path[0] != '\0')
    {
        snprintf(out_error, out_error_size, "%s line %zu: %s", location->path, line_number, message);
    }
    else
    {
        snprintf(out_error, out_error_size, "Line %zu: %s", line_number, message);
    }
}

/* Recursively expands INCLUDE directives into a flat source buffer while
   preserving source locations for later error reporting. */
static bool app_assembler_expand_source(
    const char *source,
    const char *source_path,
    AssemblerPreparedSource *prepared,
    char include_stack[][MAX_PATH],
    size_t include_depth,
    char *error_buffer,
    size_t error_buffer_size)
{
    char *mutable_source;
    char *cursor;
    size_t line_number = 0;

    if (include_depth >= 32)
    {
        snprintf(error_buffer, error_buffer_size, "INCLUDE nesting is too deep.");
        return false;
    }

    mutable_source = _strdup(source);
    if (mutable_source == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }

    cursor = mutable_source;
    while (cursor != NULL && *cursor != '\0')
    {
        char *line_end = strchr(cursor, '\n');
        char *line = cursor;
        char *analysis_line;

        if (line_end != NULL)
        {
            *line_end = '\0';
            cursor = line_end + 1;
        }
        else
        {
            cursor = NULL;
        }

        {
            size_t line_length = strlen(line);
            if (line_length > 0 && line[line_length - 1] == '\r')
            {
                line[line_length - 1] = '\0';
            }
        }
        line_number++;

        analysis_line = _strdup(line);
        if (analysis_line == NULL)
        {
            free(mutable_source);
            snprintf(error_buffer, error_buffer_size, "Out of memory.");
            return false;
        }

        app_strip_comment(analysis_line);
        {
            char mnemonic[32];
            char lhs[256];
            char rhs[256];
            char label[64];
            char *text = app_trim_inplace(analysis_line);
            size_t mnemonic_chars;
            int operand_result;
            int operand_count = 0;

            while (app_parse_leading_label(&text, label, sizeof(label)))
            {
                text = app_trim_inplace(text);
                if (*text == '\0')
                {
                    break;
                }
            }

            if (*text != '\0')
            {
                mnemonic_chars = app_read_mnemonic(text, mnemonic, sizeof(mnemonic));
                text += mnemonic_chars;
                text = app_trim_inplace(text);
                lhs[0] = '\0';
                rhs[0] = '\0';

                if (*text != '\0' && !strcmp(mnemonic, "INCLUDE"))
                {
                    char *operand_cursor = text;
                    operand_result = app_read_operand_strict(&operand_cursor, lhs, sizeof(lhs), error_buffer, error_buffer_size);
                    if (operand_result < 0)
                    {
                        AssemblerSourceLocation location = {{0}, line_number};
                        char final_error[512];
                        if (source_path != NULL)
                        {
                            snprintf(location.path, sizeof(location.path), "%s", source_path);
                        }
                        app_assembler_format_location_error(&location, line_number, error_buffer, final_error, sizeof(final_error));
                        snprintf(error_buffer, error_buffer_size, "%s", final_error);
                        free(analysis_line);
                        free(mutable_source);
                        return false;
                    }
                    if (operand_result > 0)
                    {
                        operand_count = 1;
                        operand_result = app_read_operand_strict(&operand_cursor, rhs, sizeof(rhs), error_buffer, error_buffer_size);
                        if (operand_result < 0)
                        {
                            AssemblerSourceLocation location = {{0}, line_number};
                            char final_error[512];
                            if (source_path != NULL)
                            {
                                snprintf(location.path, sizeof(location.path), "%s", source_path);
                            }
                            app_assembler_format_location_error(&location, line_number, error_buffer, final_error, sizeof(final_error));
                            snprintf(error_buffer, error_buffer_size, "%s", final_error);
                            free(analysis_line);
                            free(mutable_source);
                            return false;
                        }
                        if (operand_result > 0)
                        {
                            operand_count = 2;
                        }
                    }
                }

                if (app_equals_ignore_case(mnemonic, "INCLUDE"))
                {
                    char include_path[MAX_PATH];
                    char *include_source;
                    AssemblerSourceLocation location = {{0}, line_number};

                    if (source_path != NULL)
                    {
                        snprintf(location.path, sizeof(location.path), "%s", source_path);
                    }
                    if (operand_count != 1)
                    {
                        char final_error[512];
                        app_assembler_format_location_error(
                            &location,
                            line_number,
                            "INCLUDE expects 1 operand.",
                            final_error,
                            sizeof(final_error));
                        snprintf(error_buffer, error_buffer_size, "%s", final_error);
                        free(analysis_line);
                        free(mutable_source);
                        return false;
                    }
                    if (!app_assembler_resolve_source_path(
                            source_path,
                            lhs,
                            "INCLUDE",
                            include_path,
                            sizeof(include_path),
                            error_buffer,
                            error_buffer_size))
                    {
                        char final_error[512];
                        app_assembler_format_location_error(&location, line_number, error_buffer, final_error, sizeof(final_error));
                        snprintf(error_buffer, error_buffer_size, "%s", final_error);
                        free(analysis_line);
                        free(mutable_source);
                        return false;
                    }
                    for (size_t i = 0; i < include_depth; ++i)
                    {
                        if (_stricmp(include_stack[i], include_path) == 0)
                        {
                            char circular_error[512];
                            snprintf(circular_error, sizeof(circular_error), "Circular INCLUDE detected: %s", include_path);
                            app_assembler_format_location_error(
                                &location,
                                line_number,
                                circular_error,
                                error_buffer,
                                error_buffer_size);
                            free(analysis_line);
                            free(mutable_source);
                            return false;
                        }
                    }
                    snprintf(include_stack[include_depth], MAX_PATH, "%s", include_path);
                    if (!app_read_text_file_normalized(include_path, &include_source, error_buffer, error_buffer_size))
                    {
                        char final_error[512];
                        app_assembler_format_location_error(&location, line_number, error_buffer, final_error, sizeof(final_error));
                        snprintf(error_buffer, error_buffer_size, "%s", final_error);
                        free(analysis_line);
                        free(mutable_source);
                        return false;
                    }
                    if (!app_assembler_expand_source(
                            include_source,
                            include_path,
                            prepared,
                            include_stack,
                            include_depth + 1,
                            error_buffer,
                            error_buffer_size))
                    {
                        free(include_source);
                        free(analysis_line);
                        free(mutable_source);
                        return false;
                    }
                    free(include_source);
                    free(analysis_line);
                    continue;
                }
            }
        }

        free(analysis_line);
        if (!app_assembler_append_prepared_line(
                prepared,
                line,
                source_path,
                line_number,
                error_buffer,
                error_buffer_size))
        {
            free(mutable_source);
            return false;
        }
    }

    free(mutable_source);
    return true;
}

/* ---------------------------------------------------------------------------
   Macro expansion (preprocessing stage over the INCLUDE-expanded source).

   Definitions: `MACRO name[, params]`, `.MACRO name[, params]`,
   `name MACRO [params]` or `name: MACRO [params]`, ended by ENDM/.ENDM.
   Invocation: optional `label:` followed by the macro name and arguments.
   Parameters are substituted as whole identifiers outside quotes and
   comments; missing trailing arguments substitute as empty. Expanded
   lines inherit the invocation line's source location for diagnostics.
   --------------------------------------------------------------------------- */

typedef struct AppAssemblerMacro {
    char name[64];
    char params[16][32];
    size_t param_count;
    char **body;
    size_t body_count;
    size_t body_capacity;
} AppAssemblerMacro;

typedef struct AppAssemblerMacroLine {
    char *copy;
    char labels[200];
    char mnemonic[32];
    char head[32];
    char second[32];
    const char *operands;
    const char *second_rest;
} AppAssemblerMacroLine;

static void app_assembler_macro_parse_line(const char *line, AppAssemblerMacroLine *info)
{
    char *text;
    char label[64];
    size_t consumed;
    size_t second_consumed;

    memset(info, 0, sizeof(*info));
    info->copy = _strdup(line);
    if (info->copy == NULL)
    {
        return;
    }
    app_strip_comment(info->copy);
    text = app_trim_inplace(info->copy);

    consumed = app_read_upper_token(text, info->head, sizeof(info->head));
    info->second_rest = text + consumed;
    while (*info->second_rest != '\0' && isspace((unsigned char)*info->second_rest))
    {
        ++info->second_rest;
    }
    second_consumed = app_read_upper_token(info->second_rest, info->second,
                                           sizeof(info->second));
    info->second_rest += second_consumed;

    while (app_parse_leading_label(&text, label, sizeof(label)))
    {
        const size_t used = strlen(info->labels);
        snprintf(info->labels + used, sizeof(info->labels) - used, "%s: ", label);
        text = app_trim_inplace(text);
        if (*text == '\0')
        {
            break;
        }
    }
    consumed = app_read_mnemonic(text, info->mnemonic, sizeof(info->mnemonic));
    text += consumed;
    info->operands = app_trim_inplace(text);
}

/* Splits a parameter list into trimmed identifier tokens. Returns the
   count, or (size_t)-1 on an invalid/oversized list. */
static size_t app_assembler_macro_split_params(const char *text,
                                               char params[][32],
                                               size_t capacity)
{
    size_t count = 0;
    const char *cursor = text;

    while (*cursor != '\0')
    {
        char token[32];
        size_t length = 0;
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ',')
        {
            ++cursor;
        }
        if (*cursor == '\0')
        {
            break;
        }
        while (cursor[length] != '\0' && cursor[length] != ',')
        {
            ++length;
        }
        while (length > 0 && isspace((unsigned char)cursor[length - 1]))
        {
            --length;
        }
        if (length == 0 || length >= sizeof(token) || count >= capacity)
        {
            return (size_t)-1;
        }
        memcpy(token, cursor, length);
        token[length] = '\0';
        if (!app_is_symbol_name(token))
        {
            return (size_t)-1;
        }
        for (size_t i = 0; i < count; ++i)
        {
            if (app_equals_ignore_case(params[i], token))
            {
                return (size_t)-1;
            }
        }
        snprintf(params[count], sizeof(params[count]), "%s", token);
        ++count;
        cursor += length;
    }
    return count;
}

/* Detects a macro definition header. Returns 1 with name/params filled,
   0 when the line is not a definition, -1 for a malformed header. */
static int app_assembler_macro_definition(const AppAssemblerMacroLine *info,
                                          AppAssemblerMacro *macro)
{
    const char *params_text = NULL;

    memset(macro, 0, sizeof(*macro));
    if (strcmp(info->mnemonic, "MACRO") == 0)
    {
        if (info->labels[0] != '\0')
        {
            const char *colon = strchr(info->labels, ':');
            const size_t length = colon != NULL ? (size_t)(colon - info->labels) : 0;
            if (length == 0 || length >= sizeof(macro->name))
            {
                return -1;
            }
            memcpy(macro->name, info->labels, length);
            macro->name[length] = '\0';
            params_text = info->operands;
        }
        else
        {
            const char *cursor = info->operands;
            size_t length = 0;
            while (cursor[length] != '\0' && cursor[length] != ',' &&
                   !isspace((unsigned char)cursor[length]))
            {
                ++length;
            }
            if (length == 0 || length >= sizeof(macro->name))
            {
                return -1;
            }
            memcpy(macro->name, cursor, length);
            macro->name[length] = '\0';
            params_text = cursor + length;
        }
    }
    else if (info->labels[0] == '\0' && strcmp(info->second, "MACRO") == 0)
    {
        snprintf(macro->name, sizeof(macro->name), "%s", info->head);
        params_text = info->second_rest;
    }
    else
    {
        return 0;
    }
    if (!app_is_symbol_name(macro->name))
    {
        return -1;
    }
    macro->param_count = app_assembler_macro_split_params(
        params_text, macro->params, sizeof(macro->params) / sizeof(macro->params[0]));
    if (macro->param_count == (size_t)-1)
    {
        return -1;
    }
    return 1;
}

static const AppAssemblerMacro *app_assembler_find_macro(
    const AppAssemblerMacro *macros, size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i)
    {
        if (app_equals_ignore_case(macros[i].name, name))
        {
            return &macros[i];
        }
    }
    return NULL;
}

/* Splits invocation arguments on top-level commas (quotes and bracket
   nesting respected). Returns the count or (size_t)-1 when oversized. */
static size_t app_assembler_macro_split_args(const char *text,
                                             char arguments[][128],
                                             size_t capacity)
{
    size_t count = 0;
    size_t length = 0;
    int depth = 0;
    bool in_single = false;
    bool in_double = false;
    bool any = false;

    while (isspace((unsigned char)*text))
    {
        ++text;
    }
    if (*text == '\0')
    {
        return 0;
    }
    for (const char *cursor = text;; ++cursor)
    {
        const char ch = *cursor;
        if (ch == '\0' || (!in_single && !in_double && depth == 0 && ch == ','))
        {
            if (count >= capacity || length >= sizeof(arguments[0]))
            {
                return (size_t)-1;
            }
            while (length > 0 && isspace((unsigned char)arguments[count][length - 1]))
            {
                --length;
            }
            arguments[count][length] = '\0';
            ++count;
            length = 0;
            any = true;
            if (ch == '\0')
            {
                break;
            }
            continue;
        }
        if (ch == '\'' && !in_double)
        {
            if (!in_single && app_is_af_shadow_apostrophe(text, cursor))
            {
                /* AF' register apostrophe: ordinary character here. */
            }
            else
            {
                in_single = !in_single;
            }
        }
        else if (ch == '"' && !in_single)
        {
            in_double = !in_double;
        }
        else if (!in_single && !in_double)
        {
            if (ch == '(' || ch == '[')
            {
                ++depth;
            }
            else if ((ch == ')' || ch == ']') && depth > 0)
            {
                --depth;
            }
        }
        if (length == 0 && isspace((unsigned char)ch))
        {
            continue;
        }
        if (length + 1 >= sizeof(arguments[0]))
        {
            return (size_t)-1;
        }
        arguments[count][length++] = ch;
        (void)any;
    }
    return count;
}

/* Substitutes whole-identifier parameter references in one body line.
   Quotes and the comment tail are copied verbatim. */
static char *app_assembler_macro_substitute(
    const char *line,
    const AppAssemblerMacro *macro,
    char arguments[][128],
    size_t argument_count)
{
    size_t capacity = strlen(line) * 2 + 64;
    size_t length = 0;
    char *result = (char *)malloc(capacity);
    bool in_single = false;
    bool in_double = false;
    size_t i = 0;

    if (result == NULL)
    {
        return NULL;
    }
    while (line[i] != '\0')
    {
        const char ch = line[i];
        if (!in_single && !in_double &&
            (ch == ';' || (ch == '/' && line[i + 1] == '/')))
        {
            while (line[i] != '\0')
            {
                if (length + 2 > capacity)
                {
                    char *grown;
                    capacity *= 2;
                    grown = (char *)realloc(result, capacity);
                    if (grown == NULL)
                    {
                        free(result);
                        return NULL;
                    }
                    result = grown;
                }
                result[length++] = line[i++];
            }
            break;
        }
        if (ch == '\'' && !in_double)
        {
            if (in_single || !app_is_af_shadow_apostrophe(line, line + i))
            {
                in_single = !in_single;
            }
        }
        else if (ch == '"' && !in_single)
        {
            in_double = !in_double;
        }
        else if (!in_single && !in_double && app_is_label_start_char(ch) &&
                 (i == 0 || !app_is_label_char(line[i - 1])))
        {
            size_t end = i + 1;
            size_t replaced = (size_t)-1;
            while (app_is_label_char(line[end]))
            {
                ++end;
            }
            for (size_t p = 0; p < macro->param_count; ++p)
            {
                if (strlen(macro->params[p]) == end - i &&
                    _strnicmp(line + i, macro->params[p], end - i) == 0)
                {
                    replaced = p;
                    break;
                }
            }
            if (replaced != (size_t)-1)
            {
                const char *value = replaced < argument_count ?
                                    arguments[replaced] : "";
                const size_t value_length = strlen(value);
                if (length + value_length + 1 > capacity)
                {
                    while (length + value_length + 1 > capacity)
                    {
                        capacity *= 2;
                    }
                    {
                        char *grown = (char *)realloc(result, capacity);
                        if (grown == NULL)
                        {
                            free(result);
                            return NULL;
                        }
                        result = grown;
                    }
                }
                memcpy(result + length, value, value_length);
                length += value_length;
                i = end;
                continue;
            }
        }
        if (length + 2 > capacity)
        {
            char *grown;
            capacity *= 2;
            grown = (char *)realloc(result, capacity);
            if (grown == NULL)
            {
                free(result);
                return NULL;
            }
            result = grown;
        }
        result[length++] = ch;
        ++i;
    }
    result[length] = '\0';
    return result;
}

static bool app_assembler_macro_fail(const AssemblerSourceLocation *location,
                                     size_t fallback_line,
                                     const char *message,
                                     char *error_buffer,
                                     size_t error_buffer_size)
{
    char final_error[512];
    app_assembler_format_location_error(location, fallback_line, message,
                                        final_error, sizeof(final_error));
    snprintf(error_buffer, error_buffer_size, "%s", final_error);
    return false;
}

static bool app_assembler_expand_macro_line(
    AssemblerPreparedSource *out,
    const char *line,
    const AssemblerSourceLocation *location,
    const AppAssemblerMacro *macros,
    size_t macro_count,
    unsigned depth,
    char *error_buffer,
    size_t error_buffer_size)
{
    AppAssemblerMacroLine info;
    const AppAssemblerMacro *macro;
    char arguments[16][128];

    app_assembler_macro_parse_line(line, &info);
    if (info.copy == NULL)
    {
        snprintf(error_buffer, error_buffer_size, "Out of memory.");
        return false;
    }
    macro = app_assembler_find_macro(macros, macro_count, info.mnemonic);
    if (macro == NULL)
    {
        const bool ok = app_assembler_append_prepared_line(
            out, line, location != NULL ? location->path : NULL,
            location != NULL ? location->line_number : 0,
            error_buffer, error_buffer_size);
        free(info.copy);
        return ok;
    }
    if (depth >= 16)
    {
        char message[128];
        snprintf(message, sizeof(message),
                 "Macro expansion is too deep (recursive macro %s?).", macro->name);
        free(info.copy);
        return app_assembler_macro_fail(location, 0, message,
                                        error_buffer, error_buffer_size);
    }
    {
        char arguments_text[2048];
        if (snprintf(arguments_text, sizeof(arguments_text), "%s", info.operands) >=
            (int)sizeof(arguments_text))
        {
            free(info.copy);
            return app_assembler_macro_fail(location, 0,
                                            "Macro invocation is too long.",
                                            error_buffer, error_buffer_size);
        }
        const size_t argument_count = app_assembler_macro_split_args(
            arguments_text, arguments, sizeof(arguments) / sizeof(arguments[0]));
        if (argument_count == (size_t)-1 ||
            argument_count > macro->param_count)
        {
            char message[160];
            snprintf(message, sizeof(message),
                     "Macro %s expects %zu argument%s.",
                     macro->name, macro->param_count,
                     macro->param_count == 1 ? "" : "s");
            free(info.copy);
            return app_assembler_macro_fail(location, 0, message,
                                            error_buffer, error_buffer_size);
        }
        for (size_t i = 0; i < macro->body_count; ++i)
        {
            char *substituted = app_assembler_macro_substitute(
                macro->body[i], macro, arguments, argument_count);
            char *expanded = substituted;
            bool ok;
            if (substituted == NULL)
            {
                free(info.copy);
                snprintf(error_buffer, error_buffer_size, "Out of memory.");
                return false;
            }
            if (i == 0 && info.labels[0] != '\0')
            {
                const size_t needed = strlen(info.labels) + strlen(substituted) + 1;
                expanded = (char *)malloc(needed);
                if (expanded == NULL)
                {
                    free(substituted);
                    free(info.copy);
                    snprintf(error_buffer, error_buffer_size, "Out of memory.");
                    return false;
                }
                snprintf(expanded, needed, "%s%s", info.labels, substituted);
                free(substituted);
            }
            ok = app_assembler_expand_macro_line(out, expanded, location,
                                                 macros, macro_count, depth + 1,
                                                 error_buffer, error_buffer_size);
            free(expanded);
            if (!ok)
            {
                free(info.copy);
                return false;
            }
        }
    }
    free(info.copy);
    return true;
}

/* Collects macro definitions, expands invocations into a fresh prepared
   source, and replaces the prepared source on success. */
static bool app_assembler_expand_macros(AssemblerPreparedSource *prepared,
                                        char *error_buffer,
                                        size_t error_buffer_size)
{
    char **lines = NULL;
    size_t line_count = 0;
    AppAssemblerMacro *macros = NULL;
    size_t macro_count = 0;
    size_t macro_capacity = 0;
    AssemblerPreparedSource expanded;
    bool success = true;

    if (prepared->text == NULL)
    {
        return true;
    }
    {
        const char *cursor = prepared->text;
        while (*cursor != '\0')
        {
            const char *end = strchr(cursor, '\n');
            size_t length = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
            char *line_copy;
            if (length > 0 && cursor[length - 1] == '\r')
            {
                --length;
            }
            line_copy = (char *)malloc(length + 1);
            if (line_copy == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Out of memory.");
                return false;
            }
            memcpy(line_copy, cursor, length);
            line_copy[length] = '\0';
            {
                char **grown = (char **)realloc(lines, (line_count + 1) * sizeof(lines[0]));
                if (grown == NULL)
                {
                    free(line_copy);
                    snprintf(error_buffer, error_buffer_size, "Out of memory.");
                    success = false;
                    goto fail;
                }
                lines = grown;
            }
            lines[line_count++] = line_copy;
            if (end == NULL)
            {
                break;
            }
            cursor = end + 1;
        }
    }

    for (size_t i = 0; i < line_count && success;)
    {
        AppAssemblerMacroLine info;
        AppAssemblerMacro candidate;
        int definition;
        app_assembler_macro_parse_line(lines[i], &info);
        if (info.copy == NULL)
        {
            snprintf(error_buffer, error_buffer_size, "Out of memory.");
            success = false;
            break;
        }
        definition = app_assembler_macro_definition(&info, &candidate);
        free(info.copy);
        if (definition == 0)
        {
            ++i;
            continue;
        }
        {
            const AssemblerSourceLocation *location =
                i < prepared->line_count ? &prepared->locations[i] : NULL;
            if (definition < 0)
            {
                success = app_assembler_macro_fail(
                    location, i + 1, "Invalid MACRO definition.",
                    error_buffer, error_buffer_size);
                break;
            }
            if (app_assembler_find_macro(macros, macro_count, candidate.name) != NULL)
            {
                char message[128];
                snprintf(message, sizeof(message),
                         "Duplicate macro definition: %s", candidate.name);
                success = app_assembler_macro_fail(location, i + 1, message,
                                                   error_buffer, error_buffer_size);
                break;
            }
            if (macro_count == macro_capacity)
            {
                const size_t new_capacity = macro_capacity == 0 ? 16 : macro_capacity * 2;
                AppAssemblerMacro *grown = (AppAssemblerMacro *)realloc(
                    macros, new_capacity * sizeof(macros[0]));
                if (grown == NULL)
                {
                    snprintf(error_buffer, error_buffer_size, "Out of memory.");
                    success = false;
                    break;
                }
                macros = grown;
                macro_capacity = new_capacity;
            }
            macros[macro_count] = candidate;
            ++macro_count;
            ++i;
            {
                bool terminated = false;
                while (i < line_count)
                {
                    AppAssemblerMacroLine body_info;
                    int nested;
                    app_assembler_macro_parse_line(lines[i], &body_info);
                    if (body_info.copy == NULL)
                    {
                        snprintf(error_buffer, error_buffer_size, "Out of memory.");
                        success = false;
                        break;
                    }
                    if (strcmp(body_info.mnemonic, "ENDM") == 0)
                    {
                        free(body_info.copy);
                        ++i;
                        terminated = true;
                        break;
                    }
                    {
                        AppAssemblerMacro ignored;
                        nested = app_assembler_macro_definition(&body_info, &ignored);
                    }
                    free(body_info.copy);
                    if (nested != 0)
                    {
                        const AssemblerSourceLocation *body_location =
                            i < prepared->line_count ? &prepared->locations[i] : NULL;
                        success = app_assembler_macro_fail(
                            body_location, i + 1,
                            "Nested MACRO definitions are not supported.",
                            error_buffer, error_buffer_size);
                        break;
                    }
                    {
                        AppAssemblerMacro *macro = &macros[macro_count - 1];
                        if (macro->body_count == macro->body_capacity)
                        {
                            const size_t new_capacity =
                                macro->body_capacity == 0 ? 16 : macro->body_capacity * 2;
                            char **grown = (char **)realloc(
                                macro->body, new_capacity * sizeof(macro->body[0]));
                            if (grown == NULL)
                            {
                                snprintf(error_buffer, error_buffer_size,
                                         "Out of memory.");
                                success = false;
                                break;
                            }
                            macro->body = grown;
                            macro->body_capacity = new_capacity;
                        }
                        macro->body[macro->body_count] = _strdup(lines[i]);
                        if (macro->body[macro->body_count] == NULL)
                        {
                            snprintf(error_buffer, error_buffer_size,
                                     "Out of memory.");
                            success = false;
                            break;
                        }
                        ++macro->body_count;
                        ++i;
                    }
                }
                if (success && !terminated)
                {
                    char message[128];
                    snprintf(message, sizeof(message),
                             "Macro %s is not terminated by ENDM.",
                             macros[macro_count - 1].name);
                    success = app_assembler_macro_fail(location, 0, message,
                                                       error_buffer,
                                                       error_buffer_size);
                }
            }
        }
    }

    if (success && macro_count != 0)
    {
        bool in_definition = false;
        memset(&expanded, 0, sizeof(expanded));
        for (size_t i = 0; i < line_count && success; ++i)
        {
            const AssemblerSourceLocation *location =
                i < prepared->line_count ? &prepared->locations[i] : NULL;
            AppAssemblerMacroLine info;
            app_assembler_macro_parse_line(lines[i], &info);
            if (info.copy == NULL)
            {
                snprintf(error_buffer, error_buffer_size, "Out of memory.");
                success = false;
                break;
            }
            if (in_definition)
            {
                if (strcmp(info.mnemonic, "ENDM") == 0)
                {
                    in_definition = false;
                }
                free(info.copy);
                continue;
            }
            {
                AppAssemblerMacro ignored;
                const int definition = app_assembler_macro_definition(&info, &ignored);
                free(info.copy);
                if (definition != 0)
                {
                    in_definition = true;
                    continue;
                }
            }
            success = app_assembler_expand_macro_line(
                &expanded, lines[i], location, macros, macro_count, 0,
                error_buffer, error_buffer_size);
        }
        if (success)
        {
            free(prepared->text);
            free(prepared->locations);
            *prepared = expanded;
        }
        else
        {
            free(expanded.text);
            free(expanded.locations);
        }
    }

fail:
    for (size_t i = 0; i < macro_count; ++i)
    {
        for (size_t j = 0; j < macros[i].body_count; ++j)
        {
            free(macros[i].body[j]);
        }
        free(macros[i].body);
    }
    free(macros);
    for (size_t i = 0; i < line_count; ++i)
    {
        free(lines[i]);
    }
    free(lines);
    return success;
}

/* Builds the final source buffer used by ORG scanning and the two assembly
   passes, expanding any nested INCLUDE directives first. */
static bool app_assembler_prepare_source(
    AppState *app,
    const char *source,
    AssemblerPreparedSource *prepared,
    char *status_buffer,
    size_t status_buffer_size)
{
    char include_stack[32][MAX_PATH];
    const char *root_path = NULL;
    size_t include_depth = 0;

    memset(prepared, 0, sizeof(*prepared));
    if (app != NULL && app->debug.assembler_current_path[0] != '\0')
    {
        root_path = app->debug.assembler_current_path;
        snprintf(include_stack[0], MAX_PATH, "%s", root_path);
        include_depth = 1;
    }
    if (!app_assembler_expand_source(
            source,
            root_path,
            prepared,
            include_stack,
            include_depth,
            status_buffer,
            status_buffer_size))
    {
        app_assembler_free_prepared_source(prepared);
        return false;
    }
    if (!app_assembler_expand_macros(prepared, status_buffer, status_buffer_size))
    {
        app_assembler_free_prepared_source(prepared);
        return false;
    }
    if (prepared->text == NULL)
    {
        prepared->text = _strdup("");
        if (prepared->text == NULL)
        {
            snprintf(status_buffer, status_buffer_size, "Out of memory.");
            return false;
        }
        prepared->text_capacity = 1;
    }
    return true;
}

/* Searches for a ROM file in the current working directory, next to the EXE,
   and then one directory above the EXE to support the repo's layout. */
