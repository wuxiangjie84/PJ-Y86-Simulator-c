#include "cpu_common.h"

/* 取指：从 PC 开始读一条变长指令。valP 指向读完这条指令后的第一个字节。 */
void fetch(CPU *cpu)
{
    uint64_t byte0 = read_mem(cpu, cpu->pc, 1);
    if (cpu->stat != AOK) {
        return;
    }
    /* 首字节的高 4 位决定指令类别，低 4 位选择该类别的运算或条件。 */
    cpu->icode = (int)(byte0 >> 4);
    cpu->ifun = (int)(byte0 & 0xF);
    cpu->rA = RNONE;
    cpu->rB = RNONE;
    cpu->valC = 0;

    /* icode 从 0 到 11 连续编号。每一行描述一类指令的编码格式。 */
    typedef struct {
        int max_ifun;
        int need_regids;
        int need_valC;
    } InstrFormat;

    static const InstrFormat formats[] = {
        /*               ifun 上限, 寄存器字节, 8 字节常数 */
        [I_HALT]   = {0, 0, 0},
        [I_NOP]    = {0, 0, 0},
        [I_RRMOVQ] = {6, 1, 0},  /* 含 cmovXX */
        [I_IRMOVQ] = {0, 1, 1},
        [I_RMMOVQ] = {0, 1, 1},
        [I_MRMOVQ] = {0, 1, 1},
        [I_ALU]    = {3, 1, 0},
        [I_JMP]    = {6, 0, 1},  /* 含条件跳转 */
        [I_CALL]   = {0, 0, 1},
        [I_RET]    = {0, 0, 0},
        [I_PUSHQ]  = {0, 1, 0},
        [I_POPQ]   = {0, 1, 0}
    };

    /* 高四位还可能是 0xC～0xF，必须先排除这些非法下标。 */
    if (cpu->icode > I_POPQ) {
        cpu->stat = INS;
        return;
    }
    const InstrFormat *format = &formats[cpu->icode];
    if (cpu->ifun > format->max_ifun) {
        cpu->stat = INS;
        return;
    }

    /* halt 长 1 字节。主循环看到 HLT 后跳过后续阶段，PC 停在 halt 上。 */
    if (cpu->icode == I_HALT) {
        cpu->stat = HLT;
        return;
    }

    /*
     * 首字节已经读完。next_pc 始终指向下一个待读字节。
     * 例如 irmovq 还有 1 字节寄存器编号和 8 字节立即数。
     * 格式表只决定读哪些字段，寄存器组合是否合法仍需单独检查。
     */
    uint64_t next_pc = cpu->pc + 1;

    if (format->need_regids) {
        uint64_t reg_byte = read_mem(cpu, next_pc, 1);
        if (cpu->stat != AOK) {
            return;
        }
        /* 寄存器字节的高、低 4 位分别是 rA、rB，0xF（RNONE）表示该位置无寄存器。 */
        cpu->rA = (int)(reg_byte >> 4);
        cpu->rB = (int)(reg_byte & 0xF);
        next_pc += 1;

        int valid_reg = 1;
        if (cpu->icode == I_IRMOVQ) {
            valid_reg = (cpu->rA == RNONE && cpu->rB != RNONE);
        } else if (cpu->icode == I_PUSHQ || cpu->icode == I_POPQ) {
            valid_reg = (cpu->rA != RNONE && cpu->rB == RNONE);
        } else if (cpu->icode == I_RMMOVQ || cpu->icode == I_MRMOVQ) {
            /* 当 %rbx = 100 时，下面两条指令都把 %rax 的值写到内存地址 108。
             * rmmovq %rax, 8(%rbx)  地址 = 100 + 8 = 108
             * rmmovq %rax, 108      省略基址寄存器，valB 取 0，地址 = 0 + 108 = 108
             * 因此 rB 可以是 RNONE，rA 必须指定寄存器。 */
            valid_reg = (cpu->rA != RNONE);
        } else {
            valid_reg = (cpu->rA != RNONE && cpu->rB != RNONE);
        }
        if (!valid_reg) {
            cpu->stat = INS;
            return;
        }
    }

    /* 同一个 valC 字段按指令分别用作立即数、访存位移或转移目标。 */
    if (format->need_valC) {
        cpu->valC = read_mem(cpu, next_pc, 8);
        if (cpu->stat != AOK) {
            return;
        }
        next_pc += 8;
    }

    cpu->valP = next_pc;
}

/* 译码：先选源寄存器编号 srcA、srcB，再把寄存器里的旧值读入 valA、valB。 */
void decode(CPU *cpu)
{
    int srcA = RNONE;
    int srcB = RNONE;

    switch (cpu->icode) {
    case I_RRMOVQ:
        srcA = cpu->rA;
        break;
    case I_RMMOVQ:
    case I_ALU:
        srcA = cpu->rA;
        srcB = cpu->rB;
        break;
    case I_MRMOVQ:
        srcB = cpu->rB;
        break;
    case I_PUSHQ:
        srcA = cpu->rA;
        srcB = RSP;
        break;
    case I_POPQ:
    case I_RET:
        /* 两路都读旧 %rsp：valA 留作读栈地址，valB 送去计算弹栈后的 %rsp。 */
        srcA = RSP;
        srcB = RSP;
        break;
    case I_CALL:
        srcB = RSP;
        break;
    default:
        break;
    }

    cpu->valA = (srcA == RNONE) ? 0 : cpu->reg[srcA];
    cpu->valB = (srcB == RNONE) ? 0 : cpu->reg[srcB];
}

/* 执行：valE 保存运算结果、有效地址或新的栈指针。cnd 记录传送或跳转条件是否成立。 */
void execute(CPU *cpu)
{
    cpu->valE = 0;
    cpu->cnd = 0;

    switch (cpu->icode) {
    case I_HALT:
    case I_NOP:
        break;
    case I_RRMOVQ:
        cpu->valE = cpu->valA;
        cpu->cnd = check_cond(cpu, cpu->ifun);
        break;
    case I_IRMOVQ:
        cpu->valE = cpu->valC;
        break;
    case I_RMMOVQ:
    case I_MRMOVQ:
        /* D(rB) 的有效地址 = 基址寄存器的值 + 指令中的位移 D。 */
        cpu->valE = cpu->valB + cpu->valC;
        break;
    case I_ALU: {
        /* 按无符号数运算保留低 64 位，再用第 63 位（符号位）判断有符号溢出。 */
        int signA = (int)(cpu->valA >> 63);
        int signB = (int)(cpu->valB >> 63);
        int overflow = 0;

        switch (cpu->ifun) {
        case 0: /* addq：两数同号，结果与它们异号时溢出。 */
            cpu->valE = cpu->valB + cpu->valA;
            overflow = (signA == signB) &&
                       ((int)(cpu->valE >> 63) != signB);
            break;
        case 1: /* subq：计算 B - A。A、B 异号且结果与 B 异号时溢出。 */
            cpu->valE = cpu->valB - cpu->valA;
            overflow = (signA != signB) &&
                       ((int)(cpu->valE >> 63) != signB);
            break;
        case 2: /* andq */
            cpu->valE = cpu->valB & cpu->valA;
            break;
        case 3: /* xorq */
            cpu->valE = cpu->valB ^ cpu->valA;
            break;
        }

        /* 只有 OPq 更新条件码。andq 和 xorq 的 OF 取上面初始化的 0。 */
        cpu->zf = (cpu->valE == 0);
        cpu->sf = (int)(cpu->valE >> 63);
        cpu->of = overflow;
        break;
    }
    case I_JMP:
        cpu->cnd = check_cond(cpu, cpu->ifun);
        break;
    case I_CALL:
    case I_PUSHQ:
        /* 栈向低地址增长。压入一个 8 字节的值时，新栈顶比旧栈顶低 8。 */
        cpu->valE = cpu->valB - 8;
        break;
    case I_RET:
    case I_POPQ:
        cpu->valE = cpu->valB + 8;
        break;
    }
}

/* 访存：写内存时分别提供地址和待写的值，读内存时把读出的值放进 valM。 */
void memory_stage(CPU *cpu)
{
    cpu->valM = 0;

    switch (cpu->icode) {
    case I_RMMOVQ:
    case I_PUSHQ:
        write_mem(cpu, cpu->valE, 8, cpu->valA);
        break;
    case I_MRMOVQ:
        cpu->valM = read_mem(cpu, cpu->valE, 8);
        break;
    case I_CALL:
        /* call 在新栈顶 valE 存返回地址 valP，调用目标 valC 留给 PC 更新阶段。 */
        write_mem(cpu, cpu->valE, 8, cpu->valP);
        break;
    case I_POPQ:
    case I_RET:
        /* 从旧栈顶 valA 读出数据（popq）或返回地址（ret），valE 已指向弹栈后的栈顶。 */
        cpu->valM = read_mem(cpu, cpu->valA, 8);
        break;
    default:
        break;
    }
}

/* 写回：dstE 和 dstM 分别指定 valE 和 valM 要写入的寄存器，RNONE 表示跳过该路写回。 */
void write_back(CPU *cpu)
{
    int dstE = RNONE;
    int dstM = RNONE;

    switch (cpu->icode) {
    case I_RRMOVQ:
        /* 条件传送失败时保留 rB 原值。 */
        if (cpu->cnd) {
            dstE = cpu->rB;
        }
        break;
    case I_IRMOVQ:
    case I_ALU:
        dstE = cpu->rB;
        break;
    case I_MRMOVQ:
        dstM = cpu->rA;
        break;
    case I_PUSHQ:
    case I_CALL:
    case I_RET:
        dstE = RSP;
        break;
    case I_POPQ:
        dstE = RSP;
        dstM = cpu->rA;
        break;
    default:
        break;
    }

    /* popq %rsp 的两个目的寄存器都是 %rsp。先写 valE，再写 valM，最终保留弹出的值。 */
    if (dstE != RNONE) {
        cpu->reg[dstE] = cpu->valE;
    }
    if (dstM != RNONE) {
        cpu->reg[dstM] = cpu->valM;
    }
}

/* 更新 PC：顺序执行用 valP，call 和成立的跳转用 valC，ret 用栈中读出的 valM。 */
void update_pc(CPU *cpu)
{
    switch (cpu->icode) {
    case I_CALL:
        cpu->pc = cpu->valC;
        break;
    case I_JMP:
        if (cpu->cnd) {
            cpu->pc = cpu->valC;
        } else {
            cpu->pc = cpu->valP;
        }
        break;
    case I_RET:
        cpu->pc = cpu->valM;
        break;
    default:
        cpu->pc = cpu->valP;
        break;
    }
}
