/**
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * This source code is licensed under the MIT license found in the
 * LICENSE file in the root directory of this source tree.
 */

// RUN: %shermes -O0 -exec %s | %FileCheck --match-full-lines %s
// RUN: %shermes -O -exec %s | %FileCheck --match-full-lines %s

// Generated C and the VM must agree about CellKind values in both builds.
// Mix different runtime values to exercise the inline typeof dispatch.
function check(values) {
  for (var i = 0; i < values.length; ++i)
    print(typeof values[i]);
}

check([{}, [], check, 'string', 42, null, undefined]);
// CHECK: object
// CHECK-NEXT: object
// CHECK-NEXT: function
// CHECK-NEXT: string
// CHECK-NEXT: number
// CHECK-NEXT: object
// CHECK-NEXT: undefined
