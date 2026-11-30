// Copyright 2026 ETH Zurich and University of Bologna.
//
// SPDX-License-Identifier: Apache-2.0
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//    http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

// Author: Hong Pang <hopang@iis.ee.ethz.ch>

// SwiGLU of the already-projected gate g and value u, per element:
//   o = u * SiLU(g) = u * g * sigmoid(g) = g * u / (1 + exp(-g))

#include <stdint.h>

#include "../../exp/kernel/exp_hoist.h"
#include "swiglu.h"

// VCD window trigger
extern int64_t event_trigger;

// Registers: v1 g, v2 u, v3 -g, v11 exp(-g), v12 result. VEXP_F32M1 uses
// v0, v4-v10 and the constants in v16-v29 (v27 = 1.0).
void swiglu_vec(const float *g, const float *u, float *o, size_t len) {
#ifdef VCD_DUMP
  unsigned int strip = 0;
#endif
  size_t avl = len;
  asm volatile("vsetvli t0, zero, e32, m1, ta, ma" ::: "t0");
  VEXP_CONST_INIT_F32();
  while (avl > 0) {
#ifdef VCD_DUMP
    // VCD window: strips 5..8 of VLMAX(m1) (needs len >= 9 * VLMAX(m1))
    strip++;
    if (strip == 5)
      *(volatile int64_t *)&event_trigger = +1;
    if (strip == 9)
      *(volatile int64_t *)&event_trigger = -1;
#endif
    size_t vl;
    asm volatile("vsetvli %0, %1, e32, m1, ta, ma" : "=r"(vl) : "r"(avl));
    asm volatile("vle32.v v1, (%0)" ::"r"(g));
    asm volatile("vle32.v v2, (%0)" ::"r"(u));
    asm volatile("vfneg.v v3, v1");
    VEXP_F32M1(v11, v3);
    asm volatile("vfadd.vv v11, v11, v27");
    asm volatile("vfmul.vv v12, v1, v2");
    asm volatile("vfdiv.vv v12, v12, v11");
    asm volatile("vse32.v v12, (%0)" ::"r"(o) : "memory");
    g += vl;
    u += vl;
    o += vl;
    avl -= vl;
  }
}
