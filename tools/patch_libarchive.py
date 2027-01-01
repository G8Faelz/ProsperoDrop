#!/usr/bin/env python3
"""Our changes to libarchive's RAR5 and RAR3/RAR4 readers, applied by tools/get-deps.sh.
Running it twice changes nothing."""
from pathlib import Path

LA_DIR = Path(__file__).resolve().parent.parent / "third_party/libarchive-3.8.11/libarchive"

F_RAR5 = LA_DIR / "archive_read_support_format_rar5.c"
RAR5_CHANGES = [
    # Dictionaries above 64 MB were refused; large archives use up to 1 GB
    ("window_size > (64 * 1024 * 1024)", "window_size > (1024 * 1024 * 1024)"),
    # Encrypted data is padded to 16 bytes: what follows the last block is not another block
    ("		rar5->file.bytes_remaining -= rar5->cstate.cur_block_size;\n	} else if(rar5->cstate.switch_multivolume) {",
     "		rar5->file.bytes_remaining -= rar5->cstate.cur_block_size;\n"
     "		if(bf_is_last_block(&rar5->last_block_hdr) && !rar5->main.volume &&\n"
     "		    rar5->file.bytes_remaining > 0 && rar5->file.bytes_remaining < 16) {\n"
     "			if(ARCHIVE_OK != consume(a, rar5->file.bytes_remaining))\n"
     "				return ARCHIVE_FATAL;\n"
     "			rar5->file.bytes_remaining = 0;\n"
     "		}\n"
     "	} else if(rar5->cstate.switch_multivolume) {"),
]

RAR3_VM_CODE = r"""
/* Pure-C RAR3/RAR4 VM interpreter (GPL-3.0-or-later, clean-room from format spec) */
#define RVM_OP_MOV   0
#define RVM_OP_CMP   1
#define RVM_OP_ADD   2
#define RVM_OP_SUB   3
#define RVM_OP_JZ    4
#define RVM_OP_JNZ   5
#define RVM_OP_INC   6
#define RVM_OP_DEC   7
#define RVM_OP_JMP   8
#define RVM_OP_XOR   9
#define RVM_OP_AND   10
#define RVM_OP_OR    11
#define RVM_OP_TEST  12
#define RVM_OP_JS    13
#define RVM_OP_JNS   14
#define RVM_OP_JB    15
#define RVM_OP_JBE   16
#define RVM_OP_JA    17
#define RVM_OP_JAE   18
#define RVM_OP_PUSH  19
#define RVM_OP_POP   20
#define RVM_OP_CALL  21
#define RVM_OP_RET   22
#define RVM_OP_NOT   23
#define RVM_OP_SHL   24
#define RVM_OP_SHR   25
#define RVM_OP_SAR   26
#define RVM_OP_NEG   27
#define RVM_OP_PUSHA 28
#define RVM_OP_POPA  29
#define RVM_OP_PUSHF 30
#define RVM_OP_POPF  31
#define RVM_OP_MOVZX 32
#define RVM_OP_MOVSX 33
#define RVM_OP_XCHG  34
#define RVM_OP_MUL   35
#define RVM_OP_DIV   36
#define RVM_OP_ADC   37
#define RVM_OP_SBB   38
#define RVM_OP_PRINT 39

#define RVM_CF_OPMASK   0x03
#define RVM_CF_OP0      0x00
#define RVM_CF_OP1      0x01
#define RVM_CF_OP2      0x02
#define RVM_CF_BYTEMODE 0x04
#define RVM_CF_JUMP     0x08
#define RVM_CF_PROC     0x10
#define RVM_CF_USEFLAGS 0x20
#define RVM_CF_CHFLAGS  0x40

#define RVM_OP_TYPE_NONE   0
#define RVM_OP_TYPE_REG    1
#define RVM_OP_TYPE_INT    2
#define RVM_OP_TYPE_REGMEM 3

#define RVM_FC 1u
#define RVM_FZ 2u
#define RVM_FS 0x80000000u

#define RVM_MAX_CMDS  4096u
#define RVM_MAX_STEPS 25000000u

struct rvm_operand {
  uint8_t type;
  uint8_t base_reg; /* 0..7, or 8 for absolute address */
  uint32_t data;
};

struct rvm_cmd {
  uint8_t op;
  uint8_t bytemode;
  struct rvm_operand op1;
  struct rvm_operand op2;
};

static const uint8_t rvm_cmd_flags[40] = {
  RVM_CF_OP2 | RVM_CF_BYTEMODE,                               /* MOV   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* CMP   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* ADD   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* SUB   */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JZ    */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JNZ   */
  RVM_CF_OP1 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* INC   */
  RVM_CF_OP1 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* DEC   */
  RVM_CF_OP1 | RVM_CF_JUMP,                                   /* JMP   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* XOR   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* AND   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* OR    */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* TEST  */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JS    */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JNS   */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JB    */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JBE   */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JA    */
  RVM_CF_OP1 | RVM_CF_JUMP | RVM_CF_USEFLAGS,                 /* JAE   */
  RVM_CF_OP1,                                                 /* PUSH  */
  RVM_CF_OP1,                                                 /* POP   */
  RVM_CF_OP1 | RVM_CF_PROC,                                   /* CALL  */
  RVM_CF_OP0 | RVM_CF_PROC,                                   /* RET   */
  RVM_CF_OP1 | RVM_CF_BYTEMODE,                               /* NOT   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* SHL   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* SHR   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* SAR   */
  RVM_CF_OP1 | RVM_CF_BYTEMODE | RVM_CF_CHFLAGS,              /* NEG   */
  RVM_CF_OP0,                                                 /* PUSHA */
  RVM_CF_OP0,                                                 /* POPA  */
  RVM_CF_OP0 | RVM_CF_USEFLAGS,                               /* PUSHF */
  RVM_CF_OP0 | RVM_CF_CHFLAGS,                                /* POPF  */
  RVM_CF_OP2,                                                 /* MOVZX */
  RVM_CF_OP2,                                                 /* MOVSX */
  RVM_CF_OP2 | RVM_CF_BYTEMODE,                               /* XCHG  */
  RVM_CF_OP2 | RVM_CF_BYTEMODE,                               /* MUL   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE,                               /* DIV   */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_USEFLAGS | RVM_CF_CHFLAGS, /* ADC */
  RVM_CF_OP2 | RVM_CF_BYTEMODE | RVM_CF_USEFLAGS | RVM_CF_CHFLAGS, /* SBB */
  RVM_CF_OP0                                                  /* PRINT */
};

static uint32_t
rvm_bits_left(const struct memory_bit_reader *br)
{
  if (br->at_eof || br->offset > br->length)
    return 0;
  return (uint32_t)((br->length - br->offset) * 8 + (size_t)br->available);
}

static void
rvm_decode_arg(struct memory_bit_reader *br, struct rvm_operand *op, uint8_t bytemode)
{
  if (membr_bits(br, 1)) {
    op->type = RVM_OP_TYPE_REG;
    op->base_reg = (uint8_t)membr_bits(br, 3);
    op->data = 0;
  } else if (!membr_bits(br, 1)) {
    op->type = RVM_OP_TYPE_INT;
    op->base_reg = 0;
    op->data = bytemode ? membr_bits(br, 8) : membr_next_rarvm_number(br);
  } else {
    op->type = RVM_OP_TYPE_REGMEM;
    if (!membr_bits(br, 1)) {
      op->base_reg = (uint8_t)membr_bits(br, 3);
      op->data = 0;
    } else {
      if (!membr_bits(br, 1)) {
        op->base_reg = (uint8_t)membr_bits(br, 3);
        op->data = membr_next_rarvm_number(br);
      } else {
        op->base_reg = 8;
        op->data = membr_next_rarvm_number(br);
      }
    }
  }
}

static uint32_t
rvm_read_val(struct rar_virtual_machine *vm, const struct rvm_operand *op, uint8_t bytemode)
{
  uint32_t addr;
  if (op->type == RVM_OP_TYPE_REG) {
    uint32_t v = vm->registers[op->base_reg & 7];
    return bytemode ? (v & 0xFFu) : v;
  }
  if (op->type == RVM_OP_TYPE_INT)
    return bytemode ? (op->data & 0xFFu) : op->data;
  addr = op->data;
  if (op->base_reg < 8)
    addr = (uint32_t)(addr + vm->registers[op->base_reg]);
  addr &= VM_MEMORY_MASK;
  if (bytemode)
    return vm->memory[addr];
  return archive_le32dec(vm->memory + addr);
}

static void
rvm_write_val(struct rar_virtual_machine *vm, const struct rvm_operand *op, uint8_t bytemode, uint32_t val)
{
  uint32_t addr;
  if (op->type == RVM_OP_TYPE_REG) {
    if (bytemode)
      vm->registers[op->base_reg & 7] = (vm->registers[op->base_reg & 7] & 0xFFFFFF00u) | (val & 0xFFu);
    else
      vm->registers[op->base_reg & 7] = val;
    return;
  }
  if (op->type != RVM_OP_TYPE_REGMEM)
    return;
  addr = op->data;
  if (op->base_reg < 8)
    addr = (uint32_t)(addr + vm->registers[op->base_reg]);
  addr &= VM_MEMORY_MASK;
  if (bytemode)
    vm->memory[addr] = (uint8_t)(val & 0xFFu);
  else
    archive_le32enc(vm->memory + addr, val);
}

static uint32_t
rvm_flags_from_res(uint32_t res, uint8_t bytemode, uint32_t carry)
{
  uint32_t f;
  if (bytemode) {
    uint8_t r8 = (uint8_t)res;
    f = (r8 == 0) ? RVM_FZ : ((r8 & 0x80u) ? RVM_FS : 0u);
  } else {
    f = (res == 0) ? RVM_FZ : (res & RVM_FS);
  }
  return f | (carry ? RVM_FC : 0u);
}

static int
execute_filter_vm(struct archive_read *a, struct rar_filter *filter, struct rar_virtual_machine *vm, size_t pos)
{
  struct rar_program_code *prog = filter->prog;
  struct memory_bit_reader br;
  struct rvm_cmd *cmds;
  uint32_t ncmds = 0, ip = 0, steps = 0, flags = 0;
  uint32_t out_addr, out_len, i;
  uint32_t gd_size;

  if (!prog || !prog->bytecode || prog->bytecodelen < 2) {
    archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "No support for RAR VM program filter");
    return 0;
  }

  memset(&br, 0, sizeof(br));
  br.bytes = prog->bytecode;
  br.length = prog->bytecodelen;
  br.offset = 1;

  if (membr_bits(&br, 1)) {
    uint32_t sd_len = membr_next_rarvm_number(&br);
    if (sd_len >= VM_MEMORY_SIZE) {
      archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "Bad RAR VM static data");
      return 0;
    }
    sd_len += 1;
    for (i = 0; i < sd_len && !br.at_eof; i++)
      (void)membr_bits(&br, 8);
  }

  cmds = calloc(RVM_MAX_CMDS, sizeof(*cmds));
  if (!cmds) {
    archive_set_error(&a->archive, ENOMEM, "Out of memory");
    return 0;
  }

  while (!br.at_eof && rvm_bits_left(&br) >= 4 && ncmds < RVM_MAX_CMDS) {
    struct rvm_cmd *c = &cmds[ncmds];
    uint32_t op = membr_bits(&br, 4);
    uint8_t cf, opnum;
    if (op >= 8)
      op = ((op << 2) | membr_bits(&br, 2)) - 24;
    if (br.at_eof)
      break;
    if (op >= 40) {
      free(cmds);
      archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "Bad RAR VM opcode");
      return 0;
    }
    cf = rvm_cmd_flags[op];
    c->op = (uint8_t)op;
    c->bytemode = (cf & RVM_CF_BYTEMODE) ? (uint8_t)membr_bits(&br, 1) : 0;
    opnum = cf & RVM_CF_OPMASK;
    if (opnum >= 1) {
      rvm_decode_arg(&br, &c->op1, c->bytemode);
      if (opnum == 2)
        rvm_decode_arg(&br, &c->op2, c->bytemode);
    }
    if (br.at_eof)
      break;
    if ((cf & RVM_CF_JUMP) || op == RVM_OP_CALL) {
      if (c->op1.type == RVM_OP_TYPE_INT) {
        uint32_t addr = c->op1.data;
        if (addr >= 256)
          addr -= 256;
        else {
          if (addr >= 136)
            addr -= 264;
          else if (addr >= 16)
            addr -= 8;
          else if (addr >= 8)
            addr -= 16;
          addr = (uint32_t)(addr + ncmds);
        }
        c->op1.data = addr;
      }
    }
    ncmds++;
  }

  /* Initialize VM registers and memory */
  for (i = 0; i < 8; i++)
    vm->registers[i] = filter->initialregisters[i];
  vm->registers[6] = (uint32_t)pos;

  memset(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS, 0, PROGRAM_GLOBAL_SIZE);
  if (filter->globaldata && filter->globaldatalen > 0) {
    gd_size = filter->globaldatalen;
    if (gd_size > PROGRAM_GLOBAL_SIZE)
      gd_size = PROGRAM_GLOBAL_SIZE;
    memcpy(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS, filter->globaldata, gd_size);
  }
  if (prog->staticdata && prog->staticdatalen > 0) {
    uint32_t sd_copy = prog->staticdatalen;
    uint32_t max_sd = PROGRAM_GLOBAL_SIZE - PROGRAM_SYSTEM_GLOBAL_SIZE;
    if (sd_copy > max_sd)
      sd_copy = max_sd;
    if (filter->globaldatalen <= PROGRAM_SYSTEM_GLOBAL_SIZE)
      memcpy(vm->memory + PROGRAM_USER_GLOBAL_ADDRESS, prog->staticdata, sd_copy);
  }
  archive_le32enc(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x18, (uint32_t)pos);
  archive_le32enc(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x1C, filter->blocklength);
  archive_le32enc(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x20, 0);
  archive_le32enc(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x24, 0);
  archive_le32enc(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x2C, prog->usagecount);

  /* Execute VM bytecode */
  while (ip < ncmds) {
    const struct rvm_cmd *c = &cmds[ip];
    uint8_t bm = c->bytemode;
    uint32_t v1, v2, res, carry, next_ip = ip + 1;

    if (++steps > RVM_MAX_STEPS) {
      free(cmds);
      archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "RAR VM instruction limit exceeded");
      return 0;
    }

    switch (c->op) {
      case RVM_OP_MOV:
        v2 = rvm_read_val(vm, &c->op2, bm);
        rvm_write_val(vm, &c->op1, bm, v2);
        break;
      case RVM_OP_MOVZX:
        v2 = rvm_read_val(vm, &c->op2, 1);
        rvm_write_val(vm, &c->op1, 0, v2 & 0xFFu);
        break;
      case RVM_OP_MOVSX:
        v2 = rvm_read_val(vm, &c->op2, 1);
        rvm_write_val(vm, &c->op1, 0, (uint32_t)(int32_t)(int8_t)(v2 & 0xFFu));
        break;
      case RVM_OP_XCHG:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        rvm_write_val(vm, &c->op1, bm, v2);
        rvm_write_val(vm, &c->op2, bm, v1);
        break;
      case RVM_OP_CMP:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 - v2;
        carry = (v1 < v2) ? 1u : 0u;
        flags = rvm_flags_from_res(res, bm, carry);
        break;
      case RVM_OP_ADD:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 + v2;
        carry = bm ? (res > 0xFFu) : (res < v1);
        flags = rvm_flags_from_res(res, bm, carry);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_ADC:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        carry = (flags & RVM_FC) ? 1u : 0u;
        res = v1 + v2 + carry;
        if (bm)
          carry = (res > 0xFFu) ? 1u : 0u;
        else
          carry = (res < v1 || (carry && res == v1)) ? 1u : 0u;
        flags = rvm_flags_from_res(res, bm, carry);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_SUB:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 - v2;
        carry = (v1 < v2) ? 1u : 0u;
        flags = rvm_flags_from_res(res, bm, carry);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_SBB:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        carry = (flags & RVM_FC) ? 1u : 0u;
        res = v1 - v2 - carry;
        if (bm)
          carry = ((int32_t)v1 - (int32_t)v2 - (int32_t)carry < 0) ? 1u : 0u;
        else
          carry = (v1 < v2 || (carry && v1 == v2)) ? 1u : 0u;
        flags = rvm_flags_from_res(res, bm, carry);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_INC:
        v1 = rvm_read_val(vm, &c->op1, bm);
        res = v1 + 1u;
        flags = rvm_flags_from_res(res, bm, flags & RVM_FC);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_DEC:
        v1 = rvm_read_val(vm, &c->op1, bm);
        res = v1 - 1u;
        flags = rvm_flags_from_res(res, bm, flags & RVM_FC);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_NEG:
        v1 = rvm_read_val(vm, &c->op1, bm);
        res = 0u - v1;
        flags = rvm_flags_from_res(res, bm, (bm ? (v1 & 0xFFu) : v1) != 0);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_NOT:
        v1 = rvm_read_val(vm, &c->op1, bm);
        rvm_write_val(vm, &c->op1, bm, ~v1);
        break;
      case RVM_OP_XOR:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 ^ v2;
        flags = rvm_flags_from_res(res, bm, 0);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_AND:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 & v2;
        flags = rvm_flags_from_res(res, bm, 0);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_OR:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 | v2;
        flags = rvm_flags_from_res(res, bm, 0);
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_TEST:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        res = v1 & v2;
        flags = rvm_flags_from_res(res, bm, 0);
        break;
      case RVM_OP_SHL:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        carry = (v2 > 0 && v2 <= 32) ? ((v1 >> (bm ? (8u - (v2 & 7u)) : (32u - v2))) & 1u) : 0u;
        if (bm)
          res = (v2 < 8) ? ((v1 << v2) & 0xFFu) : 0u;
        else
          res = (v2 < 32) ? (v1 << v2) : 0u;
        flags = rvm_flags_from_res(res, bm, v2 ? carry : (flags & RVM_FC));
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_SHR:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        carry = (v2 > 0 && v2 <= (bm ? 8u : 32u)) ? ((v1 >> (v2 - 1u)) & 1u) : 0u;
        res = (v2 < (bm ? 8u : 32u)) ? (v1 >> v2) : 0u;
        flags = rvm_flags_from_res(res, bm, v2 ? carry : (flags & RVM_FC));
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      case RVM_OP_SAR: {
        int32_t sv = bm ? (int32_t)(int8_t)(rvm_read_val(vm, &c->op1, 1) & 0xFFu) : (int32_t)rvm_read_val(vm, &c->op1, 0);
        v2 = rvm_read_val(vm, &c->op2, bm);
        carry = (v2 > 0 && v2 <= 32) ? (((uint32_t)sv >> (v2 - 1u)) & 1u) : 0u;
        if (v2 >= 32)
          res = (sv < 0) ? 0xFFFFFFFFu : 0u;
        else
          res = (uint32_t)(sv >> v2);
        flags = rvm_flags_from_res(res, bm, v2 ? carry : (flags & RVM_FC));
        rvm_write_val(vm, &c->op1, bm, res);
        break;
      }
      case RVM_OP_MUL:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        rvm_write_val(vm, &c->op1, bm, v1 * v2);
        break;
      case RVM_OP_DIV:
        v1 = rvm_read_val(vm, &c->op1, bm);
        v2 = rvm_read_val(vm, &c->op2, bm);
        if (v2 != 0)
          rvm_write_val(vm, &c->op1, bm, v1 / v2);
        break;
      case RVM_OP_JMP:
        next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JZ:
        if (flags & RVM_FZ) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JNZ:
        if (!(flags & RVM_FZ)) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JS:
        if (flags & RVM_FS) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JNS:
        if (!(flags & RVM_FS)) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JB:
        if (flags & RVM_FC) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JBE:
        if (flags & (RVM_FC | RVM_FZ)) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JA:
        if (!(flags & (RVM_FC | RVM_FZ))) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_JAE:
        if (!(flags & RVM_FC)) next_ip = rvm_read_val(vm, &c->op1, 0);
        break;
      case RVM_OP_PUSH:
        v1 = rvm_read_val(vm, &c->op1, 0);
        vm->registers[7] -= 4u;
        archive_le32enc(vm->memory + (vm->registers[7] & VM_MEMORY_MASK), v1);
        break;
      case RVM_OP_POP:
        v1 = archive_le32dec(vm->memory + (vm->registers[7] & VM_MEMORY_MASK));
        vm->registers[7] += 4u;
        rvm_write_val(vm, &c->op1, 0, v1);
        break;
      case RVM_OP_CALL:
        v1 = rvm_read_val(vm, &c->op1, 0);
        vm->registers[7] -= 4u;
        archive_le32enc(vm->memory + (vm->registers[7] & VM_MEMORY_MASK), ip + 1u);
        next_ip = v1;
        break;
      case RVM_OP_RET:
        if (vm->registers[7] >= VM_MEMORY_SIZE) {
          ip = ncmds;
          continue;
        }
        next_ip = archive_le32dec(vm->memory + (vm->registers[7] & VM_MEMORY_MASK));
        vm->registers[7] += 4u;
        break;
      case RVM_OP_PUSHA: {
        uint32_t sp = vm->registers[7];
        for (int r = 7; r >= 0; r--) {
          sp -= 4u;
          archive_le32enc(vm->memory + (sp & VM_MEMORY_MASK), vm->registers[r]);
        }
        vm->registers[7] = sp;
        break;
      }
      case RVM_OP_POPA: {
        uint32_t sp = vm->registers[7];
        uint32_t saved_sp = sp + 32u;
        for (int r = 0; r < 7; r++) {
          vm->registers[r] = archive_le32dec(vm->memory + (sp & VM_MEMORY_MASK));
          sp += 4u;
        }
        vm->registers[7] = saved_sp;
        break;
      }
      case RVM_OP_PUSHF:
        vm->registers[7] -= 4u;
        archive_le32enc(vm->memory + (vm->registers[7] & VM_MEMORY_MASK), flags);
        break;
      case RVM_OP_POPF:
        flags = archive_le32dec(vm->memory + (vm->registers[7] & VM_MEMORY_MASK));
        vm->registers[7] += 4u;
        break;
      case RVM_OP_PRINT:
        break;
    }
    ip = next_ip;
  }

  free(cmds);

  out_addr = archive_le32dec(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x20) & VM_MEMORY_MASK;
  out_len = archive_le32dec(vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS + 0x24) & VM_MEMORY_MASK;
  if (out_addr + out_len > VM_MEMORY_SIZE) {
    archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "Bad RAR VM output bounds");
    return 0;
  }
  filter->filteredblockaddress = out_addr;
  filter->filteredblocklength = out_len;

  if (filter->globaldata && filter->globaldatalen > PROGRAM_SYSTEM_GLOBAL_SIZE) {
    gd_size = filter->globaldatalen;
    if (gd_size > PROGRAM_GLOBAL_SIZE)
      gd_size = PROGRAM_GLOBAL_SIZE;
    memcpy(filter->globaldata, vm->memory + PROGRAM_SYSTEM_GLOBAL_ADDRESS, gd_size);
  }
  return 1;
}
"""

F_RAR = LA_DIR / "archive_read_support_format_rar.c"
RAR_CHANGES = [
    (
        "  uint8_t *staticdata;\n  uint32_t staticdatalen;\n",
        "  uint8_t *staticdata;\n  uint32_t staticdatalen;\n  uint8_t *bytecode;\n  size_t bytecodelen;\n",
    ),
    (
        "  prog->fingerprint = __archive_crc32(0, bytes, (unsigned int)length) | ((uint64_t)length << 32);\n",
        "  prog->fingerprint = __archive_crc32(0, bytes, (unsigned int)length) | ((uint64_t)length << 32);\n"
        "  prog->bytecode = malloc(length);\n"
        "  if (!prog->bytecode) {\n"
        "    delete_program_code(prog);\n"
        "    return NULL;\n"
        "  }\n"
        "  memcpy(prog->bytecode, bytes, length);\n"
        "  prog->bytecodelen = length;\n",
    ),
    (
        "    free(prog->staticdata);\n    free(prog);\n",
        "    free(prog->staticdata);\n    free(prog->bytecode);\n    free(prog);\n",
    ),
    (
        "static int\nexecute_filter(struct archive_read *a, struct rar_filter *filter, struct rar_virtual_machine *vm, size_t pos)\n",
        RAR3_VM_CODE + "\nstatic int\nexecute_filter(struct archive_read *a, struct rar_filter *filter, struct rar_virtual_machine *vm, size_t pos)\n",
    ),
    (
        '  archive_set_error(&a->archive, ARCHIVE_ERRNO_FILE_FORMAT, "No support for RAR VM program filter");\n  return 0;\n',
        "  return execute_filter_vm(a, filter, vm, pos);\n",
    ),
]


def apply_changes(path: Path, changes):
    s = path.read_text(encoding="utf-8")
    for old, new in changes:
        if new in s:
            continue
        assert s.count(old) == 1, f"{path.name}: expected 1 match for {old[:60]!r}, found {s.count(old)}"
        s = s.replace(old, new)
    path.write_text(s, encoding="utf-8", newline="\n")


apply_changes(F_RAR5, RAR5_CHANGES)
apply_changes(F_RAR, RAR_CHANGES)
print("libarchive patched")
