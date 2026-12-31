.text
.globl _mat4_mul_neon_columns
.p2align 2
_mat4_mul_neon_columns:
    ld1     {v0.4s, v1.4s, v2.4s, v3.4s}, [x1]   // v0=A col0 .. v3=A col3

    // ---- output column 0 ----
    ld1     {v4.4s}, [x2]                         // b col0 = [b0,b1,b2,b3]
    fmul    v16.4s, v0.4s, v4.s[0]                // A0 * b0
    fmla    v16.4s, v1.4s, v4.s[1]                // + A1 * b1
    fmla    v16.4s, v2.4s, v4.s[2]                // + A2 * b2
    fmla    v16.4s, v3.4s, v4.s[3]                // + A3 * b3

    // ---- output column 1 ----
    add     x3, x2, #16
    ld1     {v5.4s}, [x3]
    fmul    v17.4s, v0.4s, v5.s[0]
    fmla    v17.4s, v1.4s, v5.s[1]
    fmla    v17.4s, v2.4s, v5.s[2]
    fmla    v17.4s, v3.4s, v5.s[3]

    // ---- output column 2 ----
    add     x3, x2, #32
    ld1     {v6.4s}, [x3]
    fmul    v18.4s, v0.4s, v6.s[0]
    fmla    v18.4s, v1.4s, v6.s[1]
    fmla    v18.4s, v2.4s, v6.s[2]
    fmla    v18.4s, v3.4s, v6.s[3]

    // ---- output column 3 ----
    add     x3, x2, #48
    ld1     {v7.4s}, [x3]
    fmul    v19.4s, v0.4s, v7.s[0]
    fmla    v19.4s, v1.4s, v7.s[1]
    fmla    v19.4s, v2.4s, v7.s[2]
    fmla    v19.4s, v3.4s, v7.s[3]
    // No operand reads remain: stores also support partial overlap.
    stp     q16, q17, [x0]
    stp     q18, q19, [x0, #32]

    ret

