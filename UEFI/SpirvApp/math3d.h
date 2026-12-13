#ifndef MATH3D_H
#define MATH3D_H

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/BaseMemoryLib.h>

#define PI 3.14159265359f

// --- Definitions ---
// Matches GPU layout. defined here, DO NOT redefine in app.c
typedef struct { float x, y, z; UINT32 color; float u, v; } Vec3;
typedef struct { UINT32 v1, v2; } Edge;
typedef struct { UINT32 a, b, c; } Triangle;

typedef struct {
    union {
        float m[4][4];
        float elements[16];
    };
} Mat4;

// --- Math Functions (Pointer Based to avoid SSE Returns) ---

// Taylor series for Sin(x)
static void Sin(float x, float *out) {
    // Normalize to -PI to PI
    while (x > PI) x -= 2 * PI;
    while (x < -PI) x += 2 * PI;

    float res = x;
    float term = x;
    for (int i = 1; i <= 6; i++) {
        term *= -1 * x * x / ((2 * i) * (2 * i + 1));
        res += term;
    }
    *out = res;
}

static void Cos(float x, float *out) {
    Sin(x + PI / 2.0f, out);
}

static void Tan(float x, float *out) {
    float s, c;
    Sin(x, &s);
    Cos(x, &c);
    if (ABS(c) < 1e-5) *out = 0;
    else *out = s / c;
}

static void Sqrt(float x, float *out) {
    if (x <= 0.0f) {
        *out = 0.0f;
        return;
    }
    float guess = (x > 1.0f) ? x : 1.0f;
    for (int i = 0; i < 14; i++) {
        guess = 0.5f * (guess + x / guess);
    }
    *out = guess;
}

// --- Matrix Functions (Pointer Based) ---

static void Mat4_Identity(Mat4 *res) {
    SetMem(res, sizeof(Mat4), 0);
    res->m[0][0] = 1.0f; res->m[1][1] = 1.0f;
    res->m[2][2] = 1.0f; res->m[3][3] = 1.0f;
}

static void Mat4_Mul(Mat4 *a, Mat4 *b, Mat4 *res) {
    Mat4 temp = {0}; // Use temp to allow A*B -> A
    for(int r=0; r<4; r++) {
        for(int c=0; c<4; c++) {
            for(int k=0; k<4; k++) {
                temp.m[r][c] += a->m[r][k] * b->m[k][c];
            }
        }
    }
    CopyMem(res, &temp, sizeof(Mat4));
}

static void Mat4_RotateX(float angle, Mat4 *res) {
    Mat4_Identity(res);
    float c, s;
    Cos(angle, &c);
    Sin(angle, &s);
    res->m[1][1] = c;  res->m[1][2] = -s;
    res->m[2][1] = s;  res->m[2][2] = c;
}

static void Mat4_RotateY(float angle, Mat4 *res) {
    Mat4_Identity(res);
    float c, s;
    Cos(angle, &c);
    Sin(angle, &s);
    res->m[0][0] = c;   res->m[0][2] = s;
    res->m[2][0] = -s;  res->m[2][2] = c;
}

static void Mat4_Translate(float x, float y, float z, Mat4 *res) {
    Mat4_Identity(res);
    res->m[0][3] = x; res->m[1][3] = y; res->m[2][3] = z;
}

static inline void Mat4_Scale(float sx, float sy, float sz, Mat4 *res) {
    Mat4_Identity(res);
    res->m[0][0] = sx; res->m[1][1] = sy; res->m[2][2] = sz;
}

// Left-handed LookAt view matrix matching Mat4_Perspective (+Z forward in view space)
static void Mat4_LookAt(
    float eyeX, float eyeY, float eyeZ,
    float targetX, float targetY, float targetZ,
    float upX, float upY, float upZ,
    Mat4 *res,
    float *outRight,
    float *outUp
) {
    float fx = targetX - eyeX;
    float fy = targetY - eyeY;
    float fz = targetZ - eyeZ;
    float flen;
    Sqrt(fx * fx + fy * fy + fz * fz, &flen);
    if (flen < 1e-6f) flen = 1.0f;
    fx /= flen; fy /= flen; fz /= flen;

    float rx = upY * fz - upZ * fy;
    float ry = upZ * fx - upX * fz;
    float rz = upX * fy - upY * fx;
    float rlen;
    Sqrt(rx * rx + ry * ry + rz * rz, &rlen);
    if (rlen < 1e-6f) rlen = 1.0f;
    rx /= rlen; ry /= rlen; rz /= rlen;

    float ux = fy * rz - fz * ry;
    float uy = fz * rx - fx * rz;
    float uz = fx * ry - fy * rx;

    Mat4_Identity(res);
    res->m[0][0] = rx; res->m[0][1] = ry; res->m[0][2] = rz; res->m[0][3] = -(rx * eyeX + ry * eyeY + rz * eyeZ);
    res->m[1][0] = ux; res->m[1][1] = uy; res->m[1][2] = uz; res->m[1][3] = -(ux * eyeX + uy * eyeY + uz * eyeZ);
    res->m[2][0] = fx; res->m[2][1] = fy; res->m[2][2] = fz; res->m[2][3] = -(fx * eyeX + fy * eyeY + fz * eyeZ);

    if (outRight != NULL) {
        outRight[0] = rx; outRight[1] = ry; outRight[2] = rz;
    }
    if (outUp != NULL) {
        outUp[0] = ux; outUp[1] = uy; outUp[2] = uz;
    }
}

static void Mat4_Perspective(float fov, float aspect, float nearPlane, float farPlane, Mat4 *res) {
    SetMem(res, sizeof(Mat4), 0);
    float t;
    Tan(fov * 0.5f, &t);
    float f = 1.0f / t;

    res->m[0][0] = f / aspect;
    res->m[1][1] = f;
    res->m[2][2] = farPlane / (farPlane - nearPlane);
    res->m[2][3] = (-farPlane * nearPlane) / (farPlane - nearPlane);
    res->m[3][2] = 1.0f;
}

// Left-handed orthographic projection matching Mat4_LookAt (+Z forward, NDC Z in [0, 1])
static void Mat4_Ortho(
    float left, float right,
    float bottom, float top,
    float nearPlane, float farPlane,
    Mat4 *res
) {
    SetMem(res, sizeof(Mat4), 0);
    res->m[0][0] = 2.0f / (right - left);
    res->m[1][1] = 2.0f / (top - bottom);
    res->m[2][2] = 1.0f / (farPlane - nearPlane);
    res->m[0][3] = -(right + left) / (right - left);
    res->m[1][3] = -(top + bottom) / (top - bottom);
    res->m[2][3] = -nearPlane / (farPlane - nearPlane);
    res->m[3][3] = 1.0f;
}

#endif