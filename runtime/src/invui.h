/* HD inventory UI overlay (invui.c), drawn by the renderer before Present when GT_INVUI=1. */
#pragma once
#include <stdint.h>
#include <d3d11.h>
#include <d3dcompiler.h>

typedef ID3DBlob *(*InvuiCompileFn)(const char *src, const char *target);
void invui_draw(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *bb_rtv, uint32_t bb_w,
                uint32_t bb_h, float wide_k, int overscan, InvuiCompileFn compile_fn);
/* The same picture once more (the in-between frame of GT_FG=2): no frame counted, no time passes */
void invui_draw_again(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11RenderTargetView *bb_rtv, uint32_t bb_w, uint32_t bb_h,
                      float wide_k, InvuiCompileFn compile_fn);
void invui_rs_toggle(int port);   /* RECOMP SETTINGS page (F1, pause menu) */
int invui_rs_open(void);
int invui_rs_input(int port, uint16_t buttons, const uint8_t *analog, int16_t lx, int16_t ly);   /* 1: page open, hide input */
