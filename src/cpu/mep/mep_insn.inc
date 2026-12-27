// clang-format off: a table
// The MeP instruction table: MEP_INSN(name, first halfword, second halfword, body).
//
// The bit patterns and most bodies are ported from mepulator's src/insn.in
// (Copyright (c) 2018 Ilya Zhuravlev, MIT; see THIRD_PARTY_NOTICES.md). Where that
// file and the published MeP description disagree, the description is followed; each
// such entry says so, and docs/hardware/mep.md lists them.
//
// A pattern is 16 bits, most significant first; letters are operand fields. Bodies
// see the processor as `c`, the first halfword as `op` and the second as `ext`, and use the
// functions of MepOps in mep_decode.cpp.

// MEP_PLAIN: it changes nothing but general registers, $hi, $lo and $sar, and does not ask
// where it is. MEP_ON: it may reach memory, branch or fail, but no control register changes
// that MepCpu::run looks at between instructions. Runs are made of these (MepCpu::Run).
#ifndef MEP_PLAIN
#define MEP_PLAIN MEP_INSN
#define MEP_ON MEP_INSN
#endif

// ---- moves
MEP_PLAIN(mov_rm,      "0000_nnnn_mmmm_0000", "", rn(c, op) = rm(c, op);)
MEP_PLAIN(mov_imm8,    "0101_nnnn_iiii_iiii", "", rn(c, op) = sext(op & 0xFF, 8);)
MEP_PLAIN(mov_imm16,   "1100_nnnn_0000_0001", "iiii_iiii_iiii_iiii", rn(c, op) = simm16(ext);)
MEP_PLAIN(movu_imm16,  "1100_nnnn_0001_0001", "iiii_iiii_iiii_iiii", rn(c, op) = ext;)
MEP_PLAIN(movh,        "1100_nnnn_0010_0001", "iiii_iiii_iiii_iiii", rn(c, op) = ext << 16;)
MEP_PLAIN(movu_imm24,  "1101_0nnn_IIII_IIII", "iiii_iiii_iiii_iiii", rn3(c, op) = ext << 8 | (op & 0xFF);)

// ---- arithmetic and logic
MEP_PLAIN(add,         "0110_nnnn_iiii_ii00", "", rn(c, op) += sext((op >> 2) & 0x3F, 6);)
MEP_PLAIN(add3_sp,     "0100_nnnn_0iii_ii00", "", rn(c, op) = sp(c) + (op & 0x7C);)
MEP_PLAIN(add3_rl,     "1001_nnnn_mmmm_llll", "", rl(c, op) = rn(c, op) + rm(c, op);)
MEP_PLAIN(add3_imm16,  "1100_nnnn_mmmm_0000", "iiii_iiii_iiii_iiii", rn(c, op) = rm(c, op) + simm16(ext);)
MEP_PLAIN(sub,         "0000_nnnn_mmmm_0100", "", rn(c, op) -= rm(c, op);)
MEP_PLAIN(neg,         "0000_nnnn_mmmm_0001", "", rn(c, op) = 0u - rm(c, op);)
MEP_PLAIN(and_rm,       "0001_nnnn_mmmm_0001", "", rn(c, op) &= rm(c, op);)
MEP_PLAIN(or_rm,       "0001_nnnn_mmmm_0000", "", rn(c, op) |= rm(c, op);)
MEP_PLAIN(xor_rm,       "0001_nnnn_mmmm_0010", "", rn(c, op) ^= rm(c, op);)
MEP_PLAIN(nor,         "0001_nnnn_mmmm_0011", "", rn(c, op) = ~(rn(c, op) | rm(c, op));)
MEP_PLAIN(and3,        "1100_nnnn_mmmm_0101", "iiii_iiii_iiii_iiii", rn(c, op) = rm(c, op) & ext;)
MEP_PLAIN(or3,         "1100_nnnn_mmmm_0100", "iiii_iiii_iiii_iiii", rn(c, op) = rm(c, op) | ext;)
MEP_PLAIN(xor3,        "1100_nnnn_mmmm_0110", "iiii_iiii_iiii_iiii", rn(c, op) = rm(c, op) ^ ext;)
MEP_PLAIN(slt3_r0,     "0000_nnnn_mmmm_0010", "", c.gpr[0] = static_cast<std::int32_t>(rn(c, op)) < static_cast<std::int32_t>(rm(c, op));)
MEP_PLAIN(sltu3_r0,    "0000_nnnn_mmmm_0011", "", c.gpr[0] = rn(c, op) < rm(c, op);)
MEP_PLAIN(slt3_imm5,   "0110_nnnn_iiii_i001", "", c.gpr[0] = static_cast<std::int32_t>(rn(c, op)) < static_cast<std::int32_t>(imm5(op));)
MEP_PLAIN(sltu3_imm5,  "0110_nnnn_iiii_i101", "", c.gpr[0] = rn(c, op) < imm5(op);)
MEP_PLAIN(slt3_imm16,  "1100_nnnn_mmmm_0010", "iiii_iiii_iiii_iiii",
         rn(c, op) = static_cast<std::int32_t>(rm(c, op)) < static_cast<std::int32_t>(simm16(ext));)
MEP_PLAIN(sltu3_imm16, "1100_nnnn_mmmm_0011", "iiii_iiii_iiii_iiii", rn(c, op) = rm(c, op) < ext;)
MEP_PLAIN(sra_rm,      "0010_nnnn_mmmm_1101", "", rn(c, op) = sra(rn(c, op), rm(c, op) & 31);)
MEP_PLAIN(srl_rm,      "0010_nnnn_mmmm_1100", "", rn(c, op) >>= rm(c, op) & 31;)
MEP_PLAIN(sll_rm,      "0010_nnnn_mmmm_1110", "", rn(c, op) <<= rm(c, op) & 31;)
MEP_PLAIN(sra_imm5,    "0110_nnnn_iiii_i011", "", rn(c, op) = sra(rn(c, op), imm5(op));)
MEP_PLAIN(srl_imm5,    "0110_nnnn_iiii_i010", "", rn(c, op) >>= imm5(op);)
MEP_PLAIN(sll_imm5,    "0110_nnnn_iiii_i110", "", rn(c, op) <<= imm5(op);)
MEP_PLAIN(sll3,        "0110_nnnn_iiii_i111", "", c.gpr[0] = rn(c, op) << imm5(op);)
MEP_PLAIN(extb,        "0001_nnnn_0000_1101", "", rn(c, op) = sext(rn(c, op), 8);)
MEP_PLAIN(exth,        "0001_nnnn_0010_1101", "", rn(c, op) = sext(rn(c, op), 16);)
MEP_PLAIN(extub,       "0001_nnnn_1000_1101", "", rn(c, op) &= 0xFF;)
MEP_PLAIN(extuh,       "0001_nnnn_1010_1101", "", rn(c, op) &= 0xFFFF;)
MEP_PLAIN(sl1ad3,      "0010_nnnn_mmmm_0110", "", c.gpr[0] = (rn(c, op) << 1) + rm(c, op);)
MEP_PLAIN(sl2ad3,      "0010_nnnn_mmmm_0111", "", c.gpr[0] = (rn(c, op) << 2) + rm(c, op);)
// Description: the signed overflow flag of the sum or difference (mepulator: carry, borrow).
MEP_PLAIN(advck3,      "0000_nnnn_mmmm_0111", "",
         const std::uint32_t sum = rn(c, op) + rm(c, op);
         c.gpr[0] = ((~(rn(c, op) ^ rm(c, op)) & (rn(c, op) ^ sum)) >> 31) & 1;)
MEP_PLAIN(sbvck3,      "0000_nnnn_mmmm_0101", "",
         const std::uint32_t diff = rn(c, op) - rm(c, op);
         c.gpr[0] = (((rn(c, op) ^ rm(c, op)) & (rn(c, op) ^ diff)) >> 31) & 1;)
// Description, little-endian: $sar = 32 - 8 * ((disp + rm) & 3); big-endian: 8 * ((disp + rm) & 3).
MEP_PLAIN(ssarb,       "0001_00ii_mmmm_1100", "",
         const std::uint32_t bits = ((rm(c, op) + ((op >> 8) & 3)) & 3) * 8;
         c.ctrl[mepreg::sar] = c.swapped_lanes ? bits : 32 - bits;)
// Description: the high word of (rn:rm) shifted left by $sar & 0x3f (mepulator: a right shift).
MEP_PLAIN(fsft,        "0010_nnnn_mmmm_1111", "",
         const std::uint64_t wide = (static_cast<std::uint64_t>(rn(c, op)) << 32 | rm(c, op)) << (c.ctrl[mepreg::sar] & 0x3F);
         rn(c, op) = static_cast<std::uint32_t>(wide >> 32);)

// ---- loads and stores
MEP_ON(sb,          "0000_nnnn_mmmm_1000", "", c.store(rm(c, op), 1, rn(c, op));)
MEP_ON(sh_rm,       "0000_nnnn_mmmm_1001", "", c.store(rm(c, op), 2, rn(c, op));)
MEP_ON(sw_rm,       "0000_nnnn_mmmm_1010", "", c.store(rm(c, op), 4, rn(c, op));)
MEP_ON(lbu_rm,      "0000_nnnn_mmmm_1011", "", rn(c, op) = c.load(rm(c, op), 1);)
MEP_ON(lb_rm,       "0000_nnnn_mmmm_1100", "", rn(c, op) = sext(c.load(rm(c, op), 1), 8);)
MEP_ON(lh_rm,       "0000_nnnn_mmmm_1101", "", rn(c, op) = sext(c.load(rm(c, op), 2), 16);)
MEP_ON(lw_rm,       "0000_nnnn_mmmm_1110", "", rn(c, op) = c.load(rm(c, op), 4);)
MEP_ON(lhu_rm,      "0000_nnnn_mmmm_1111", "", rn(c, op) = c.load(rm(c, op), 2);)
MEP_ON(sb_disp16,   "1100_nnnn_mmmm_1000", "dddd_dddd_dddd_dddd", c.store(rm(c, op) + simm16(ext), 1, rn(c, op));)
MEP_ON(sh_disp16,   "1100_nnnn_mmmm_1001", "dddd_dddd_dddd_dddd", c.store(rm(c, op) + simm16(ext), 2, rn(c, op));)
MEP_ON(sw_disp16,   "1100_nnnn_mmmm_1010", "dddd_dddd_dddd_dddd", c.store(rm(c, op) + simm16(ext), 4, rn(c, op));)
MEP_ON(lbu_disp16,  "1100_nnnn_mmmm_1011", "dddd_dddd_dddd_dddd", rn(c, op) = c.load(rm(c, op) + simm16(ext), 1);)
MEP_ON(lb_disp16,   "1100_nnnn_mmmm_1100", "dddd_dddd_dddd_dddd", rn(c, op) = sext(c.load(rm(c, op) + simm16(ext), 1), 8);)
MEP_ON(lh_disp16,   "1100_nnnn_mmmm_1101", "dddd_dddd_dddd_dddd", rn(c, op) = sext(c.load(rm(c, op) + simm16(ext), 2), 16);)
MEP_ON(lw_disp16,   "1100_nnnn_mmmm_1110", "dddd_dddd_dddd_dddd", rn(c, op) = c.load(rm(c, op) + simm16(ext), 4);)
MEP_ON(lhu_disp16,  "1100_nnnn_mmmm_1111", "dddd_dddd_dddd_dddd", rn(c, op) = c.load(rm(c, op) + simm16(ext), 2);)
MEP_ON(sw_sp,       "0100_nnnn_0ddd_dd10", "", c.store(sp(c) + (op & 0x7C), 4, rn(c, op));)
MEP_ON(lw_sp,       "0100_nnnn_0ddd_dd11", "", rn(c, op) = c.load(sp(c) + (op & 0x7C), 4);)
MEP_ON(sw_tp,       "0100_0nnn_1ddd_dd10", "", c.store(tp(c) + (op & 0x7C), 4, rn3(c, op));)
MEP_ON(lw_tp,       "0100_0nnn_1ddd_dd11", "", rn3(c, op) = c.load(tp(c) + (op & 0x7C), 4);)
MEP_ON(lbu_disp7,   "0100_1nnn_1ddd_dddd", "", rn3(c, op) = c.load(tp(c) + (op & 0x7F), 1);)
MEP_ON(sb_disp7,    "1000_0nnn_0ddd_dddd", "", c.store(tp(c) + (op & 0x7F), 1, rn3(c, op));)
MEP_ON(sh_disp7,    "1000_0nnn_1ddd_ddd0", "", c.store(tp(c) + (op & 0x7E), 2, rn3(c, op));)
MEP_ON(lb_disp7,    "1000_1nnn_0ddd_dddd", "", rn3(c, op) = sext(c.load(tp(c) + (op & 0x7F), 1), 8);)
MEP_ON(lh_disp7,    "1000_1nnn_1ddd_ddd0", "", rn3(c, op) = sext(c.load(tp(c) + (op & 0x7E), 2), 16);)
MEP_ON(lhu_disp7,   "1000_1nnn_1ddd_ddd1", "", rn3(c, op) = c.load(tp(c) + (op & 0x7E), 2);)
MEP_ON(sw_abs24,    "1110_nnnn_DDDD_DD10", "dddd_dddd_dddd_dddd", c.store(ext << 8 | (op & 0xFC), 4, rn(c, op));)
MEP_ON(lw_abs24,    "1110_nnnn_DDDD_DD11", "dddd_dddd_dddd_dddd", rn(c, op) = c.load(ext << 8 | (op & 0xFC), 4);)

// ---- branches. A displacement is relative to the instruction's own address.
MEP_INSN(bra,         "1011_dddd_dddd_ddd0", "", c.branch(c.pc_ + sext(op & 0xFFE, 12));)
MEP_ON(beqz,        "1010_nnnn_dddd_ddd0", "", if (rn(c, op) == 0) c.branch(c.pc_ + sext(op & 0xFE, 8));)
MEP_ON(bnez,        "1010_nnnn_dddd_ddd1", "", if (rn(c, op) != 0) c.branch(c.pc_ + sext(op & 0xFE, 8));)
MEP_ON(beqi,        "1110_nnnn_iiii_0000", "dddd_dddd_dddd_dddd", if (rn(c, op) == imm4(op)) c.branch(c.pc_ + disp17(ext));)
MEP_ON(bnei,        "1110_nnnn_iiii_0100", "dddd_dddd_dddd_dddd", if (rn(c, op) != imm4(op)) c.branch(c.pc_ + disp17(ext));)
MEP_ON(bgei,        "1110_nnnn_iiii_1000", "dddd_dddd_dddd_dddd",
         if (static_cast<std::int32_t>(rn(c, op)) >= static_cast<std::int32_t>(imm4(op))) c.branch(c.pc_ + disp17(ext));)
MEP_ON(blti,        "1110_nnnn_iiii_1100", "dddd_dddd_dddd_dddd",
         if (static_cast<std::int32_t>(rn(c, op)) < static_cast<std::int32_t>(imm4(op))) c.branch(c.pc_ + disp17(ext));)
MEP_ON(beq,         "1110_nnnn_mmmm_0001", "dddd_dddd_dddd_dddd", if (rn(c, op) == rm(c, op)) c.branch(c.pc_ + disp17(ext));)
MEP_ON(bne,         "1110_nnnn_mmmm_0101", "dddd_dddd_dddd_dddd", if (rn(c, op) != rm(c, op)) c.branch(c.pc_ + disp17(ext));)
MEP_INSN(bsr_disp12,  "1011_dddd_dddd_ddd1", "", c.ctrl[mepreg::lp] = c.next_pc_; c.branch(c.pc_ + sext(op & 0xFFE, 12));)
MEP_INSN(bsr_disp24,  "1101_1DDD_DDDD_1001", "dddd_dddd_dddd_dddd", c.ctrl[mepreg::lp] = c.next_pc_; c.branch(c.pc_ + sext(target24(op, ext), 24));)
MEP_INSN(jmp_rm,      "0001_0000_mmmm_1110", "", c.branch_or_change_mode(rm(c, op));)
MEP_INSN(jmp_target24,"1101_1TTT_TTTT_1000", "tttt_tttt_tttt_tttt", c.branch((c.pc_ & 0xF0000000) | target24(op, ext));)
MEP_INSN(jsr,         "0001_0000_mmmm_1111", "", const std::uint32_t target = rm(c, op); c.ctrl[mepreg::lp] = c.next_pc_; c.branch(target);)
MEP_INSN(ret,         "0111_0000_0000_0010", "", c.branch_or_change_mode(c.ctrl[mepreg::lp]);)

// ---- repeat. The block is $rpb up to the instruction after $rpe; see MepCpu::run.
MEP_INSN(repeat,      "1110_nnnn_0000_1001", "dddd_dddd_dddd_dddd",
         c.ctrl[mepreg::rpb] = c.next_pc_;
         c.ctrl[mepreg::rpe] = (c.pc_ + disp17(ext)) & (c.bundles() ? ~7u : ~1u);
         c.ctrl[mepreg::rpc] = rn(c, op);)
// Bit 0 of $rpe marks an endless loop. The description calls $rpc undefined afterwards;
// the reference simulator leaves 1 there, and so does this.
MEP_INSN(erepeat,     "1110_0000_0001_1001", "dddd_dddd_dddd_dddd",
         c.ctrl[mepreg::rpb] = c.next_pc_;
         c.ctrl[mepreg::rpe] = ((c.pc_ + disp17(ext)) & (c.bundles() ? ~7u : ~1u)) | 1;
         c.ctrl[mepreg::rpc] = 1;)

// ---- control
MEP_INSN(stc,         "0111_nnnn_iiii_100I", "", c.write_ctrl(csrn(op), rn(c, op));)
MEP_ON(ldc,         "0111_nnnn_iiii_101I", "", rn(c, op) = c.read_ctrl(csrn(op));)
MEP_ON(dsp,         "1111_nnnn_mmmm_0000", "cccc_cccc_cccc_cccc",
         const auto code = static_cast<std::uint16_t>(ext);
         if (!c.media_core || (!c.bits.execute(code, rn(c, op), rm(c, op)) && !c.bins.execute(code, rn(c, op), rm(c, op))))
             c.reserved_instruction(op, static_cast<int>(ext & 0xFFFF));)
MEP_INSN(stcb,        "1111_nnnn_0000_0100", "aaaa_aaaa_aaaa_aaaa", c.control_bus_write(ext, rn(c, op));)
MEP_INSN(ldcb,        "1111_nnnn_0001_0100", "aaaa_aaaa_aaaa_aaaa", rn(c, op) = c.control_bus_read(ext);)
MEP_INSN(stcb_r,      "0111_nnnn_mmmm_1100", "", c.control_bus_write(rm(c, op), rn(c, op));)
MEP_INSN(ldcb_r,      "0111_nnnn_mmmm_1101", "", rn(c, op) = c.control_bus_read(rm(c, op));)
MEP_INSN(di,          "0111_0000_0000_0000", "", c.ctrl[mepreg::psw] &= ~meppsw::iec;)
MEP_INSN(ei,          "0111_0000_0001_0000", "", c.ctrl[mepreg::psw] |= meppsw::iec;)
MEP_INSN(reti,        "0111_0000_0001_0010", "", c.return_from_exception();)
MEP_INSN(sleep,       "0111_0000_0110_0010", "", c.sleeping_ = true;)
MEP_INSN(halt,        "0111_0000_0010_0010", "", c.ctrl[mepreg::psw] |= meppsw::halt; c.sleeping_ = true;)
MEP_INSN(break_insn,  "0111_0000_0011_0010", "", c.enter_exception(c.pc_, 4, 0x10);)
// Description: swi only raises a request bit in $exc; it is taken at the next
// instruction boundary if $psw enables it (mepulator: taken at once).
MEP_INSN(swi,         "0111_0000_00ii_0110", "", c.ctrl[mepreg::exc] |= 1u << (4 + ((op >> 4) & 3));)
MEP_PLAIN(syncm,       "0111_0000_0001_0001", "", )
// Prefetch hints: a matter of time only.
MEP_PLAIN(pref,        "0111_iiii_mmmm_0101", "", if (c.clock) c.clock->prefetch(rm(c, op));)
MEP_PLAIN(prefd,       "1111_iiii_mmmm_0011", "dddd_dddd_dddd_dddd", if (c.clock) c.clock->prefetch(rm(c, op) + simm16(ext));)
// These belong to options (coprocessor, cache, debug unit) that the Cmep is modelled
// without; the description makes them reserved instructions then.
MEP_INSN(synccp,      "0111_0000_0010_0001", "", if (!c.media_core) c.reserved_instruction(op);)
MEP_INSN(cache,       "0111_iiii_mmmm_0100", "",
         if (!c.media_core)
             c.reserved_instruction(op);
         else if (c.clock)
             c.clock->command((op >> 8) & 15, rm(c, op));)
MEP_INSN(dret,        "0111_0000_0001_0011", "", c.reserved_instruction(op);)
MEP_INSN(dbreak,      "0111_0000_0011_0011", "", c.reserved_instruction(op);)
MEP_INSN(jsrv,        "0001_1000_mmmm_1111", "",
         if (c.media_core) c.call_in_other_mode(rm(c, op)); else c.reserved_instruction(op);)
MEP_INSN(bsrv,        "1101_1DDD_DDDD_1011", "dddd_dddd_dddd_dddd",
         if (c.media_core) c.call_in_other_mode(c.pc_ + sext(target24(op, ext), 24)); else c.reserved_instruction(op, ext);)

// ---- the vector unit (Venezia's cores only, see ivc2.h): loads, stores and branches on
// its flags. Words and smaller take the low half of a register and are sign-extended on
// the way in, except the two marked u.
MEP_ON(swcpi,       "0011_nnnn_mmmm_0000", "", if (!vector_unit(c, op)) return; store_vector(c, rm(c, op), 4, vn(c, op)); rm(c, op) += 4;)
MEP_ON(lwcpi,       "0011_nnnn_mmmm_0001", "", if (!vector_unit(c, op)) return; vn(c, op) = load_vector(c, rm(c, op), 4); rm(c, op) += 4;)
MEP_ON(smcpi,       "0011_nnnn_mmmm_0010", "", if (!vector_unit(c, op)) return; store_vector(c, rm(c, op), 8, vn(c, op)); rm(c, op) += 8;)
MEP_ON(lmcpi,       "0011_nnnn_mmmm_0011", "", if (!vector_unit(c, op)) return; vn(c, op) = load_vector(c, rm(c, op), 8); rm(c, op) += 8;)
MEP_ON(swcp,        "0011_nnnn_mmmm_1000", "", if (!vector_unit(c, op)) return; store_vector(c, rm(c, op), 4, vn(c, op));)
MEP_ON(lwcp,        "0011_nnnn_mmmm_1001", "", if (!vector_unit(c, op)) return; vn(c, op) = load_vector(c, rm(c, op), 4);)
MEP_ON(smcp,        "0011_nnnn_mmmm_1010", "", if (!vector_unit(c, op)) return; store_vector(c, rm(c, op), 8, vn(c, op));)
MEP_ON(lmcp,        "0011_nnnn_mmmm_1011", "", if (!vector_unit(c, op)) return; vn(c, op) = load_vector(c, rm(c, op), 8);)
MEP_ON(swcp_disp16, "1111_nnnn_mmmm_1100", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; store_vector(c, rm(c, op) + simm16(ext), 4, vn(c, op));)
MEP_ON(lwcp_disp16, "1111_nnnn_mmmm_1101", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = load_vector(c, rm(c, op) + simm16(ext), 4);)
MEP_ON(smcp_disp16, "1111_nnnn_mmmm_1110", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; store_vector(c, rm(c, op) + simm16(ext), 8, vn(c, op));)
MEP_ON(lmcp_disp16, "1111_nnnn_mmmm_1111", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = load_vector(c, rm(c, op) + simm16(ext), 8);)
// The address is stepped afterwards. MM 00 adds the displacement; 10 and 11 go round in the ring
// of $mb0 and $me0 or of $mb1 and $me1 (step_address).
MEP_ON(sbcpa,       "1111_nnnn_mmmm_0101", "0000_MMdd_dddd_dddd", stepped(c, op, ext, [&] { store_vector(c, rm(c, op), 1, vn(c, op)); });)
MEP_ON(shcpa,       "1111_nnnn_mmmm_0101", "0001_MMdd_dddd_dddd", stepped(c, op, ext, [&] { store_vector(c, rm(c, op), 2, vn(c, op)); });)
MEP_ON(swcpa,       "1111_nnnn_mmmm_0101", "0010_MMdd_dddd_dddd", stepped(c, op, ext, [&] { store_vector(c, rm(c, op), 4, vn(c, op)); });)
MEP_ON(smcpa,       "1111_nnnn_mmmm_0101", "0011_MMdd_dddd_dddd", stepped(c, op, ext, [&] { store_vector(c, rm(c, op), 8, vn(c, op)); });)
MEP_ON(lbcpa,       "1111_nnnn_mmmm_0101", "0100_MMdd_dddd_dddd", stepped(c, op, ext, [&] { vn(c, op) = load_vector(c, rm(c, op), 1); });)
MEP_ON(lhcpa,       "1111_nnnn_mmmm_0101", "0101_MMdd_dddd_dddd", stepped(c, op, ext, [&] { vn(c, op) = load_vector(c, rm(c, op), 2); });)
MEP_ON(lwcpa,       "1111_nnnn_mmmm_0101", "0110_MMdd_dddd_dddd", stepped(c, op, ext, [&] { vn(c, op) = load_vector(c, rm(c, op), 4); });)
MEP_ON(lmcpa,       "1111_nnnn_mmmm_0101", "0111_MMdd_dddd_dddd", stepped(c, op, ext, [&] { vn(c, op) = load_vector(c, rm(c, op), 8); });)
MEP_ON(lbucpa,      "1111_nnnn_mmmm_0101", "1100_00dd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = c.load(rm(c, op), 1); rm(c, op) += disp10(ext);)
MEP_ON(lhucpa,      "1111_nnnn_mmmm_0101", "1101_00dd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = c.load(rm(c, op) & ~1u, 2); rm(c, op) += disp10(ext);)
MEP_ON(sbcp,        "1111_nnnn_mmmm_0110", "0000_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; store_vector(c, rm(c, op) + disp12(ext), 1, vn(c, op));)
MEP_ON(shcp,        "1111_nnnn_mmmm_0110", "0001_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; store_vector(c, rm(c, op) + disp12(ext), 2, vn(c, op));)
MEP_ON(lbcp,        "1111_nnnn_mmmm_0110", "0100_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = load_vector(c, rm(c, op) + disp12(ext), 1);)
MEP_ON(lhcp,        "1111_nnnn_mmmm_0110", "0101_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = load_vector(c, rm(c, op) + disp12(ext), 2);)
MEP_ON(lbucp,       "1111_nnnn_mmmm_0110", "1100_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = c.load(rm(c, op) + disp12(ext), 1);)
MEP_ON(lhucp,       "1111_nnnn_mmmm_0110", "1101_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; vn(c, op) = c.load((rm(c, op) + disp12(ext)) & ~1u, 2);)
MEP_ON(bcpeq,       "1101_1000_0000_0100", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; if (!(vflags(c) & 1)) c.branch(c.pc_ + disp17(ext));)
MEP_ON(bcpne,       "1101_1000_0000_0101", "dddd_dddd_dddd_dddd", if (!vector_unit(c, op, static_cast<int>(ext))) return; if (vflags(c) & 1) c.branch(c.pc_ + disp17(ext));)
MEP_ON(vector_op,   "1111_xxxx_xxxx_0111", "xxxx_xxxx_xxxx_xxxx", c.vector_instruction(op, ext);)

// ---- bit manipulation
MEP_ON(bsetm,       "0010_0iii_mmmm_0000", "", c.store(rm(c, op), 1, c.load(rm(c, op), 1) | bit3(op));)
MEP_ON(bclrm,       "0010_0iii_mmmm_0001", "", c.store(rm(c, op), 1, c.load(rm(c, op), 1) & ~bit3(op));)
MEP_ON(bnotm,       "0010_0iii_mmmm_0010", "", c.store(rm(c, op), 1, c.load(rm(c, op), 1) ^ bit3(op));)
MEP_ON(btstm,       "0010_0iii_mmmm_0011", "", c.gpr[0] = c.load(rm(c, op), 1) & bit3(op);)
MEP_ON(tas,         "0010_nnnn_mmmm_0100", "",
         const std::uint32_t addr = rm(c, op);
         const std::uint32_t old = c.load(addr, 1);
         c.store(addr, 1, 1);
         rn(c, op) = old;)

// ---- multiply and divide
MEP_PLAIN(mul,         "0001_nnnn_mmmm_0100", "", set_hi_lo(c, smul(rn(c, op), rm(c, op)));)
MEP_PLAIN(mulu,        "0001_nnnn_mmmm_0101", "", set_hi_lo(c, umul(rn(c, op), rm(c, op)));)
MEP_PLAIN(mulr,        "0001_nnnn_mmmm_0110", "", set_hi_lo(c, smul(rn(c, op), rm(c, op))); rn(c, op) = c.ctrl[mepreg::lo];)
MEP_PLAIN(mulru,       "0001_nnnn_mmmm_0111", "", set_hi_lo(c, umul(rn(c, op), rm(c, op))); rn(c, op) = c.ctrl[mepreg::lo];)
MEP_PLAIN(madd,        "1111_nnnn_mmmm_0001", "0011_0000_0000_0100", set_hi_lo(c, hi_lo(c) + smul(rn(c, op), rm(c, op)));)
MEP_PLAIN(maddu,       "1111_nnnn_mmmm_0001", "0011_0000_0000_0101", set_hi_lo(c, hi_lo(c) + umul(rn(c, op), rm(c, op)));)
MEP_PLAIN(maddr,       "1111_nnnn_mmmm_0001", "0011_0000_0000_0110", set_hi_lo(c, hi_lo(c) + smul(rn(c, op), rm(c, op))); rn(c, op) = c.ctrl[mepreg::lo];)
MEP_PLAIN(maddru,      "1111_nnnn_mmmm_0001", "0011_0000_0000_0111", set_hi_lo(c, hi_lo(c) + umul(rn(c, op), rm(c, op))); rn(c, op) = c.ctrl[mepreg::lo];)
// Description: a zero divisor raises the zero-divide exception (mepulator: clears $hi and $lo).
MEP_ON(div,         "0001_nnnn_mmmm_1000", "",
         const auto lhs = static_cast<std::int32_t>(rn(c, op));
         const auto rhs = static_cast<std::int32_t>(rm(c, op));
         if (rhs == 0) {
             c.zero_divide();
         } else if (lhs == INT32_MIN && rhs == -1) {
             c.ctrl[mepreg::lo] = 0x80000000u;
             c.ctrl[mepreg::hi] = 0;
         } else {
             c.ctrl[mepreg::lo] = static_cast<std::uint32_t>(lhs / rhs);
             c.ctrl[mepreg::hi] = static_cast<std::uint32_t>(lhs % rhs);
         })
MEP_ON(divu,        "0001_nnnn_mmmm_1001", "",
         if (rm(c, op) == 0) {
             c.zero_divide();
         } else {
             const std::uint32_t lhs = rn(c, op);
             const std::uint32_t rhs = rm(c, op);
             c.ctrl[mepreg::lo] = lhs / rhs;
             c.ctrl[mepreg::hi] = lhs % rhs;
         })

// ---- the 0xF..1 group, told apart by the second halfword
MEP_PLAIN(ldz,         "1111_nnnn_mmmm_0001", "0000_0000_0000_0000", rn(c, op) = clz32(rm(c, op));)
// Description: both wrap at 32 bits (mepulator widens to 64).
MEP_PLAIN(ave,         "1111_nnnn_mmmm_0001", "0000_0000_0000_0010", rn(c, op) = sra(rn(c, op) + rm(c, op) + 1, 1);)
MEP_PLAIN(abs,         "1111_nnnn_mmmm_0001", "0000_0000_0000_0011",
         const std::uint32_t diff = rn(c, op) - rm(c, op);
         rn(c, op) = (diff >> 31) ? 0u - diff : diff;)
MEP_PLAIN(min,         "1111_nnnn_mmmm_0001", "0000_0000_0000_0100",
         if (static_cast<std::int32_t>(rm(c, op)) < static_cast<std::int32_t>(rn(c, op))) rn(c, op) = rm(c, op);)
MEP_PLAIN(max,         "1111_nnnn_mmmm_0001", "0000_0000_0000_0101",
         if (static_cast<std::int32_t>(rm(c, op)) > static_cast<std::int32_t>(rn(c, op))) rn(c, op) = rm(c, op);)
MEP_PLAIN(minu,        "1111_nnnn_mmmm_0001", "0000_0000_0000_0110", if (rm(c, op) < rn(c, op)) rn(c, op) = rm(c, op);)
MEP_PLAIN(maxu,        "1111_nnnn_mmmm_0001", "0000_0000_0000_0111", if (rm(c, op) > rn(c, op)) rn(c, op) = rm(c, op);)
MEP_PLAIN(sadd,        "1111_nnnn_mmmm_0001", "0000_0000_0000_1000",
         rn(c, op) = saturate(static_cast<std::int64_t>(static_cast<std::int32_t>(rn(c, op))) + static_cast<std::int32_t>(rm(c, op)));)
MEP_PLAIN(saddu,       "1111_nnnn_mmmm_0001", "0000_0000_0000_1001",
         const std::uint64_t sum = static_cast<std::uint64_t>(rn(c, op)) + rm(c, op);
         rn(c, op) = sum > 0xFFFFFFFFull ? 0xFFFFFFFFu : static_cast<std::uint32_t>(sum);)
MEP_PLAIN(ssub,        "1111_nnnn_mmmm_0001", "0000_0000_0000_1010",
         rn(c, op) = saturate(static_cast<std::int64_t>(static_cast<std::int32_t>(rn(c, op))) - static_cast<std::int32_t>(rm(c, op)));)
MEP_PLAIN(ssubu,       "1111_nnnn_mmmm_0001", "0000_0000_0000_1011", rn(c, op) = rn(c, op) > rm(c, op) ? rn(c, op) - rm(c, op) : 0u;)
MEP_PLAIN(clip,        "1111_nnnn_0000_0001", "0001_0000_iiii_i000",
         const std::uint32_t bits = (ext >> 3) & 31;
         const auto value = static_cast<std::int32_t>(rn(c, op));
         if (bits == 0) {
             rn(c, op) = 0;
         } else {
             const auto high = static_cast<std::int32_t>((1u << (bits - 1)) - 1);
             const std::int32_t low = -high - 1;
             rn(c, op) = static_cast<std::uint32_t>(std::clamp(value, low, high));
         })
MEP_PLAIN(clipu,       "1111_nnnn_0000_0001", "0001_0000_iiii_i001",
         const std::uint32_t bits = (ext >> 3) & 31;
         const auto value = static_cast<std::int32_t>(rn(c, op));
         const std::uint32_t high = (1u << bits) - 1;
         if (bits == 0 || value < 0)
             rn(c, op) = 0;
         else if (static_cast<std::uint32_t>(value) > high)
             rn(c, op) = high;)
// Description (the C5 additions, from the reference simulator): the old value of rl
// is compared with memory, zero-extended; rl takes the memory value; equal stores rn
// (mepulator compares with rn, stores rl and sign-extends).
MEP_ON(casb3,       "1111_nnnn_mmmm_0001", "0010_llll_0000_0000", compare_and_swap(c, rm(c, op), 1, ext_rl(c, ext), rn(c, op));)
MEP_ON(cash3,       "1111_nnnn_mmmm_0001", "0010_llll_0000_0001", compare_and_swap(c, rm(c, op), 2, ext_rl(c, ext), rn(c, op));)
MEP_ON(casw3,       "1111_nnnn_mmmm_0001", "0010_llll_0000_0010", compare_and_swap(c, rm(c, op), 4, ext_rl(c, ext), rn(c, op));)

#undef MEP_PLAIN
#undef MEP_ON
