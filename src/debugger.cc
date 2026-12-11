#include "debugger.h"

#include <array>
#include <charconv>
#include <iostream>
#include <memory>
#include <print>
#include <sstream>
#include <string>
#include <string_view>

#include "decoder.h"
#include "disassembler.h"
#include "register_file.h"

namespace rv32i_emu {

namespace {

enum class Command : u8 { kHelp, kBreak, kBreaks, kStep, kContinue, kRegs, kPc, kRestart, kQuit, kUnknown };

struct CommandSpec {
  Command command;
  std::string_view name;
  std::string_view alias;
  std::string_view usage;
};

constexpr std::array kCommands{
    CommandSpec{.command = Command::kHelp, .name = "help", .alias = "h", .usage = "h[elp]"},
    CommandSpec{.command = Command::kBreak, .name = "break", .alias = "b", .usage = "b[reak] <hex address>"},
    CommandSpec{.command = Command::kBreaks, .name = "breaks", .alias = "", .usage = "breaks"},
    CommandSpec{.command = Command::kStep, .name = "step", .alias = "s", .usage = "s[tep]"},
    CommandSpec{.command = Command::kContinue, .name = "continue", .alias = "c", .usage = "c[ontinue]"},
    CommandSpec{.command = Command::kRegs, .name = "regs", .alias = "", .usage = "regs"},
    CommandSpec{.command = Command::kPc, .name = "pc", .alias = "", .usage = "pc"},
    CommandSpec{.command = Command::kRestart, .name = "restart", .alias = "r", .usage = "r[estart]"},
    CommandSpec{.command = Command::kQuit, .name = "quit", .alias = "q", .usage = "q[uit]"},
};

Command FindCommand(std::string_view s) {
  if (s.empty()) {
    return Command::kHelp;
  }

  for (const auto& spec : kCommands) {
    if (s == spec.name || s == spec.alias) {
      return spec.command;
    }
  }

  return Command::kUnknown;
}

}  // namespace

Debugger::ExitReason Debugger::Run() {
  std::string previous_command;

  PrintCurrentInstruction();

  while (true) {
    std::print("(rv32i_emu) ");

    std::string line;
    if (!std::getline(std::cin, line)) {
      std::println();
      return ExitReason::kQuit;
    }

    if (line.empty()) line = previous_command;

    std::istringstream input(line);
    std::string command;
    input >> command;

    switch (FindCommand(command)) {
      case Command::kStep:
        previous_command = Step() ? "s" : "";
        break;

      case Command::kContinue:
        Continue();
        previous_command.clear();
        break;

      case Command::kBreak: {
        std::string address_argument;
        std::string extra_argument;

        if (!(input >> address_argument) || input >> extra_argument) {
          std::println("usage: b[reak] <hex address>");
          continue;
        }

        AddBreakpoint(address_argument);
        previous_command.clear();
        break;
      }

      case Command::kBreaks:
        previous_command.clear();

        if (breakpoints_.empty()) {
          std::println("no breakpoints set.");
        }

        for (const u32 breakpoint : breakpoints_) {
          std::println("{:#010x}", breakpoint);
        }

        break;

      case Command::kRegs:
        PrintRegisters();
        previous_command = "regs";
        break;

      case Command::kRestart:
        return ExitReason::kRestart;

      case Command::kPc:
        std::println("pc: {:#010x}", hart_.pc());
        previous_command = "pc";
        break;

      case Command::kQuit:
        return ExitReason::kQuit;

      case Command::kUnknown:
        std::println("unknown command: {}", command);
        break;

      case Command::kHelp:
        for (const auto& spec : kCommands) {
          std::println("{}", spec.usage);
        }
        break;
    }
  }
}

std::expected<void, Hart::Trap> Debugger::Step() {
  breakpoint_stop_.reset();

  const u32 old_pc = hart_.pc();
  const RegisterFile before = hart_.registers();
  const auto result = hart_.Step(memory_);

  if (!result) {
    PrintInstruction(old_pc, "trapped");
    return result;
  }

  PrintInstruction(old_pc, "executed");

  constexpr u8 kRegisterCount = 32;
  for (u8 index = 1; index < kRegisterCount; ++index) {
    const u32 old_value = before.ReadRegister(index);
    const u32 new_value = hart_.registers().ReadRegister(index);

    if (old_value != new_value) {
      std::println("x{}: {:#010x} -> {:#010x}", index, old_value, new_value);
    }
  }

  PrintCurrentInstruction();
  return result;
}

void Debugger::Continue() {
  bool skip_breakpoint = breakpoint_stop_ == hart_.pc();
  breakpoint_stop_.reset();

  while (true) {
    const u32 pc = hart_.pc();

    if (!skip_breakpoint && breakpoints_.contains(pc)) {
      breakpoint_stop_ = pc;
      std::println("breakpoint hit at {:#010x}", pc);
      PrintCurrentInstruction();
      return;
    }

    skip_breakpoint = false;

    if (!hart_.Step(memory_)) {
      PrintInstruction(pc, "trapped");
      return;
    }
  }
}

void Debugger::AddBreakpoint(std::string_view address_argument) {
  std::string_view address_text = address_argument;
  if (address_text.starts_with("0x") || address_text.starts_with("0X")) {
    address_text.remove_prefix(2);
  }

  u32 address = 0;
  const char* last = std::to_address(address_text.end());
  const auto [end, error] = std::from_chars(std::to_address(address_text.begin()), last, address, 16);

  if (error != std::errc{} || end != last) {
    std::println("invalid address: {}", address_argument);
    return;
  }

  if (!IsValidAddress(address)) {
    std::println("invalid breakpoint address: {:#010x}", address);
    return;
  }

  const auto [unused, inserted] = breakpoints_.insert(address);
  if (inserted)
    std::println("breakpoint set at {:#010x}", address);
  else
    std::println("breakpoint already exists at {:#010x}", address);
}

bool Debugger::IsValidAddress(u32 address) const { return address % 4 == 0 && memory_.ReadWord(address).has_value(); }

void Debugger::PrintRegisters() const {
  for (u8 row = 0; row < 8; ++row) {
    for (u8 column = 0; column < 4; ++column) {
      const u8 index = static_cast<u8>(row + (column * 8));
      std::print("x{:<2}: {:#010x}{}", index, hart_.registers().ReadRegister(index), column == 3 ? "\n" : "  ");
    }
  }
}

void Debugger::PrintInstruction(u32 pc, std::string_view label) const {
  const auto raw = memory_.ReadWord(pc);

  if (!raw) {
    std::println("{:<8} {:#010x}: <instruction access fault>", label, pc);
    return;
  }

  const auto instruction = Decode(*raw);

  if (!instruction) {
    std::println("{:<8} {:#010x}: <unknown> ({:#010x})", label, pc, *raw);
    return;
  }

  std::println("{:<8} {:#010x}: {}", label, pc, Disassemble(*instruction));
}

void Debugger::PrintCurrentInstruction() const { PrintInstruction(hart_.pc(), "next"); }

}  // namespace rv32i_emu
