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

// GeGLU of the already-projected gate g and value u, per element, with the
// tanh approximation of GELU:
//   o = 0.5 * g * u * (1 + tanh(t)),  t = sqrt(2/pi) * (g + 0.044715 * g^3)
// Since 0.5 * (1 + tanh(t)) = 1 / (1 + exp(-2t)), this is computed exactly as
//   o = g * u / (1 + exp(-2t)),
//   -2t = -2 * sqrt(2/pi) * g * (1 + 0.044715 * g^2)

#include <stdint.h>

#include "../../exp/kernel/exp_hoist.h"
#include "geglu.h"

// VCD window trigger
extern int64_t event_trigger;

// Registers: v1 g, v2 u, v3 -2t, v11 exp(-2t), v12 result, v14 0.044715,
// v15 -2*sqrt(2/pi). VEXP_F32M1 uses v0, v4-v10 and the constants in
// v16-v29 (v27 = 1.0).
void geglu_vec(const float *g, const float *u, float *o, size_t len) {
#ifdef VCD_DUMP
  unsigned int strip = 0;
#endif
  size_t avl = len;
  asm volatile("vsetvli t0, zero, e32, m1, ta, ma" ::: "t0");
  VEXP_CONST_INIT_F32();
  asm volatile("vfmv.v.f v14, %0" ::"f"(0.044715f));
  asm volatile("vfmv.v.f v15, %0" ::"f"(-1.5957691216057308f));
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
    asm volatile("vfmul.vv v3, v1, v1");
    asm volatile("vfmadd.vv v3, v14, v27");
    asm volatile("vfmul.vv v3, v3, v1");
    asm volatile("vfmul.vv v3, v3, v15");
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
