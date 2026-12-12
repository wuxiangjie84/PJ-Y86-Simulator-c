#include "cpu_common.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* Y86 按小端序存放数据：最低地址存最低 8 位。第 i 个字节在 64 位数中需左移 8 * i 位。 */
uint64_t read_mem(CPU *cpu, uint64_t addr, unsigned size)
{
    uint64_t value = 0;

    /* 先检查长度再做减法，避免 addr + size 回绕后把越界地址误判为合法。 */
    if (size > MEM_SIZE || addr > MEM_SIZE - size) {
        cpu->stat = ADR;
        return 0;
    }
    for (unsigned i = 0; i < size; i++) {
        value |= (uint64_t)cpu->memory[addr + i] << (8 * i);
    }
    return value;
}

void write_mem(CPU *cpu, uint64_t addr, unsigned size, uint64_t value)
{
    if (size > MEM_SIZE || addr > MEM_SIZE - size) {
        cpu->stat = ADR;
        return;
    }
    for (unsigned i = 0; i < size; i++) {
        cpu->memory[addr + i] = (uint8_t)(value >> (8 * i));
    }
}

/* jXX 和 cmovXX 共用 ifun 编码。按有符号数比较时，用 SF ^ OF 修正溢出对符号位的影响。 */
int check_cond(const CPU *cpu, int ifun)
{
    switch (ifun) {
    case 0: /* 无条件 */
        return 1;
    case 1: /* 小于或等于 */
        return (cpu->sf ^ cpu->of) || cpu->zf;
    case 2: /* 小于 */
        return cpu->sf ^ cpu->of;
    case 3: /* 等于 */
        return cpu->zf;
    case 4: /* 不等于 */
        return !cpu->zf;
    case 5: /* 大于或等于 */
        return !(cpu->sf ^ cpu->of);
    case 6: /* 大于 */
        return !(cpu->sf ^ cpu->of) && !cpu->zf;
    default:
        return 0;
    }
}

static int hex_digit(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/*
 * 读入一行并在末尾补 '\0'，遇到换行符时保留它。扩容后的缓冲区交给调用者继续使用。
 * 返回 1 表示读到一行，0 表示没有读到字符（调用者检查 ferror），-1 表示扩容失败。
 */
static int read_line(char **line, size_t *capacity, FILE *input)
{
    size_t length = 0;
    int c;
    while ((c = fgetc(input)) != EOF) {
        /* 当前字符和末尾的 '\0' 各占一个字节。 */
        if (length + 2 > *capacity) {
            size_t new_capacity = *capacity ? *capacity * 2 : 128;
            char *grown = realloc(*line, new_capacity);
            if (!grown) {
                return -1;
            }
            *line = grown;
            *capacity = new_capacity;
        }
        (*line)[length++] = (char)c;
        if (c == '\n') {
            break;
        }
    }
    if (length == 0 && c == EOF) {
        return 0;
    }
    (*line)[length] = '\0';
    return 1;
}

/* .yo 每行按“十六进制地址: 机器码 | 汇编注释”解析，一对十六进制数字写成一个字节。 */
static int load_program(CPU *cpu, FILE *input)
{
    char *line = NULL;
    size_t capacity = 0, line_number = 0;
    int result = 0, status = 0;

    while ((status = read_line(&line, &capacity, input)) > 0) {
        line_number++;
        char *comment = strchr(line, '|');
        if (comment) {
            *comment = '\0';
        }
        char *colon = strchr(line, ':');
        if (!colon) {
            continue;
        }
        *colon = '\0';
        char *address = line;
        while (isspace((unsigned char)*address)) {
            address++;
        }
        char *data = colon + 1;
        while (isspace((unsigned char)*data)) {
            data++;
        }
        if (!*address || !*data) {
            continue;
        }

        char *end;
        errno = 0;
        if (*address == '-') {
            goto invalid;
        }
        uintmax_t addr = strtoumax(address, &end, 16);
        while (isspace((unsigned char)*end)) {
            end++;
        }
        if (errno || end == address || *end) {
            goto invalid;
        }

        while (*data) {
            while (isspace((unsigned char)*data)) {
                data++;
            }
            if (!*data) {
                break;
            }
            int high = hex_digit((unsigned char)data[0]);
            int low = data[1] ? hex_digit((unsigned char)data[1]) : -1;
            if (high < 0 || low < 0) {
                goto invalid;
            }
            /* 跳过内存范围外的字节。地址达到整数上限时停在那里，防止回绕到 0。 */
            if (addr < MEM_SIZE) {
                cpu->memory[addr] = (uint8_t)((high << 4) | low);
            }
            if (addr < UINTMAX_MAX) {
                addr++;
            }
            data += 2;
        }
        continue;
invalid:
        fprintf(stderr, "Invalid .yo input at line %zu\n", line_number);
        result = -1;
        break;
    }
    if (status < 0) {
        fputs("Out of memory reading .yo input\n", stderr);
        result = -1;
    }
    if (ferror(input)) {
        perror("Reading .yo input");
        result = -1;
    }
    free(line);
    return result;
}

/* 寄存器值和内存值按有符号数输出。最高位为 1 时，从 -1 减去该值到 UINT64_MAX 的距离。 */
static int64_t signed_value(uint64_t value)
{
    if (value <= INT64_MAX) {
        return (int64_t)value;
    }
    return -1 - (int64_t)(UINT64_MAX - value);
}

static void dump_state(const CPU *cpu)
{
    static const char *names[] = {
        "rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
        "r8", "r9", "r10", "r11", "r12", "r13", "r14"
    };
    printf("{\"CC\":{\"ZF\":%d,\"SF\":%d,\"OF\":%d},\"MEM\":{",
           cpu->zf, cpu->sf, cpu->of);
    /* MEM 只输出非零的 8 字节块；键是块的起始字节地址。 */
    int first = 1;
    for (unsigned addr = 0; addr < MEM_SIZE; addr += 8) {
        uint64_t value = 0;
        for (unsigned i = 0; i < 8; i++) {
            value |= (uint64_t)cpu->memory[addr + i] << (8 * i);
        }
        if (value) {
            printf("%s\"%u\":%" PRId64, first ? "" : ",", addr, signed_value(value));
            first = 0;
        }
    }
    printf("},\"PC\":%" PRIu64 ",\"REG\":{", cpu->pc);
    for (unsigned i = 0; i < 15; i++) {
        printf("%s\"%s\":%" PRId64, i ? "," : "", names[i], signed_value(cpu->reg[i]));
    }
    printf("},\"STAT\":%d}", cpu->stat);
}

int main(void)
{
    CPU cpu = {0};
    cpu.stat = AOK;
    cpu.zf = 1;
    cpu.icode = I_NOP;
    cpu.rA = cpu.rB = RNONE;
    if (load_program(&cpu, stdin) != 0) {
        return 1;
    }
    puts("[");
    int first = 1;
    /* 每条指令输出一次快照，触发停机或异常的最后一条也会输出。 */
    while (cpu.stat == AOK) {
        fetch(&cpu);
        if (cpu.stat == AOK) {
            decode(&cpu);
            execute(&cpu);
            memory_stage(&cpu);
            /* 当前框架在访存越界后仍执行写回；此时保留出错指令的 PC。 */
            write_back(&cpu);
            if (cpu.stat == AOK) {
                update_pc(&cpu);
            }
        }
        if (!first) {
            puts(",");
        }
        dump_state(&cpu);
        first = 0;
    }
    puts("\n]");
    return ferror(stdout) ? 1 : 0;
}
