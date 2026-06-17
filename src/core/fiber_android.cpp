/**
 * @file        rex/core/fiber_android.cpp
 * @brief       Android (bionic) backend for rex::thread::Fiber.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @note        bionic does not implement the POSIX ucontext switching API
 *              (getcontext/makecontext/swapcontext are absent on Android), so
 *              fibers use a minimal hand-written aarch64 context switch that
 *              saves/restores the AAPCS64 callee-saved registers (x19-x28, fp,
 *              lr) and the callee-saved SIMD registers (d8-d15). The full call
 *              stack is preserved on each fiber's own stack, so mid-function
 *              resume works exactly like the ucontext path on other platforms.
 */

#include <rex/platform.h>

#if REX_PLATFORM_ANDROID

#include <rex/thread/fiber.h>

#include <cstdint>
#include <cstring>

extern "C" {

// Saves the current callee-saved register context onto the current stack,
// stores the resulting stack pointer into *save_sp, then loads target_sp and
// restores its saved context, returning into that fiber.
//   x0 = void** save_sp   (out: where to record the suspended stack pointer)
//   x1 = void*  target_sp (in:  the stack pointer to resume)
void rex_fiber_swap(void** save_sp, void* target_sp);

}  // extern "C"

// 12 GPR slots (x19-x28, x29/fp, x30/lr) + 8 FP slots (d8-d15) = 160 bytes,
// 16-byte aligned. x29 is at offset 80, x30 at offset 88.
__asm__(
    ".text\n"
    ".globl rex_fiber_swap\n"
    ".p2align 2\n"
    "rex_fiber_swap:\n"
    "  sub  sp, sp, #160\n"
    "  stp  x19, x20, [sp, #0]\n"
    "  stp  x21, x22, [sp, #16]\n"
    "  stp  x23, x24, [sp, #32]\n"
    "  stp  x25, x26, [sp, #48]\n"
    "  stp  x27, x28, [sp, #64]\n"
    "  stp  x29, x30, [sp, #80]\n"
    "  stp  d8,  d9,  [sp, #96]\n"
    "  stp  d10, d11, [sp, #112]\n"
    "  stp  d12, d13, [sp, #128]\n"
    "  stp  d14, d15, [sp, #144]\n"
    "  mov  x2, sp\n"
    "  str  x2, [x0]\n"      // *save_sp = sp
    "  mov  sp, x1\n"        // sp = target_sp
    "  ldp  x19, x20, [sp, #0]\n"
    "  ldp  x21, x22, [sp, #16]\n"
    "  ldp  x23, x24, [sp, #32]\n"
    "  ldp  x25, x26, [sp, #48]\n"
    "  ldp  x27, x28, [sp, #64]\n"
    "  ldp  x29, x30, [sp, #80]\n"
    "  ldp  d8,  d9,  [sp, #96]\n"
    "  ldp  d10, d11, [sp, #112]\n"
    "  ldp  d12, d13, [sp, #128]\n"
    "  ldp  d14, d15, [sp, #144]\n"
    "  add  sp, sp, #160\n"
    "  ret\n");

namespace rex::thread {

thread_local Fiber* Fiber::tls_current_ = nullptr;

namespace {
constexpr size_t kContextBytes = 160;
constexpr size_t kLrSlot = 88;  // byte offset of x30 within the saved frame
}  // namespace

Fiber* Fiber::ConvertCurrentThread() {
  auto* f = new Fiber();
  // sp_ is filled in by rex_fiber_swap the first time this fiber is suspended.
  f->is_thread_fiber_ = true;
  tls_current_ = f;
  return f;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  auto* f = new Fiber();
  f->entry_ = entry;
  f->arg_ = arg;
  f->stack_.resize(stack_size);

  // Build an initial saved frame at the top of the new stack so the first swap
  // restores x30 = Trampoline and lands running on this fiber's stack.
  auto top = reinterpret_cast<uintptr_t>(f->stack_.data()) + f->stack_.size();
  top &= ~static_cast<uintptr_t>(15);  // 16-byte align
  top -= kContextBytes;
  auto* frame = reinterpret_cast<uint8_t*>(top);
  std::memset(frame, 0, kContextBytes);
  // On first resume rex_fiber_swap will `ret` into the x30 we plant here.
  auto trampoline = reinterpret_cast<uintptr_t>(&Fiber::Trampoline);
  std::memcpy(frame + kLrSlot, &trampoline, sizeof(trampoline));
  f->sp_ = frame;
  return f;
}

/*static*/ void Fiber::Trampoline() {
  // tls_current_ was updated by SwitchTo before the swap resumed us here.
  Fiber* f = tls_current_;
  f->entry_(f->arg_);
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = tls_current_;
  tls_current_ = target;
  rex_fiber_swap(&from->sp_, target->sp_);
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    tls_current_ = nullptr;
  }
  // stack_ is released by the vector destructor.
  delete this;
}

}  // namespace rex::thread

#endif  // REX_PLATFORM_ANDROID
