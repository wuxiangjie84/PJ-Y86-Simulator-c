#ifndef CPU_COMMON_H
#define CPU_COMMON_H

#include <stdint.h>
#include <stdio.h>

#define MEM_SIZE 8192

enum { AOK = 1, HLT, ADR, INS };
/* 寄存器编号和指令类别的枚举值直接对应机器码中的 4 位编码。 */
enum {
    RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI,
    R8, R9, R10, R11, R12, R13, R14, RNONE
};
/*
 * I_RRMOVQ 包含 rrmovq 和 cmovXX，I_JMP 包含 jmp 和条件跳转。
 * 这两类的 ifun 为 0 时无条件执行，为 1～6 时检查对应条件。I_ALU 对应 OPq。
 */
enum {
    I_HALT, I_NOP, I_RRMOVQ, I_IRMOVQ, I_RMMOVQ, I_MRMOVQ,
    I_ALU, I_JMP, I_CALL, I_RET, I_PUSHQ, I_POPQ
};

typedef struct {
    uint8_t memory[MEM_SIZE];
    uint64_t reg[16];      /* 0～14 为通用寄存器，编号 15 是占位符 RNONE。 */
    uint64_t pc;           /* 当前指令首字节的地址。 */
    uint64_t valC, valP;   /* 取指得到的常数、顺序执行时下一条指令的地址。 */
    uint64_t valA, valB;   /* 译码阶段从源寄存器读出的两个操作数。 */
    uint64_t valE, valM;   /* 执行阶段算出的结果、访存阶段读出的数据。 */
    int stat;              /* AOK 运行，HLT 停机，ADR 地址越界，INS 指令编码非法。 */
    int zf, sf, of;        /* 运算结果为零、结果符号位为 1、有符号溢出。 */
    int icode, ifun;       /* 指令类别及其功能码。 */
    int rA, rB;            /* 从指令中取出的寄存器编号。 */
    int cnd;               /* 条件传送或跳转的条件是否成立。 */
} CPU;

uint64_t read_mem(CPU *cpu, uint64_t addr, unsigned size);
void write_mem(CPU *cpu, uint64_t addr, unsigned size, uint64_t value);
int check_cond(const CPU *cpu, int ifun);
void fetch(CPU *cpu);
void decode(CPU *cpu);
void execute(CPU *cpu);
void memory_stage(CPU *cpu);
void write_back(CPU *cpu);
void update_pc(CPU *cpu);

#endif
