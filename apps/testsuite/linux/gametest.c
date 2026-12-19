/**********************************************************
 *   Desktop Operating System
 *   Copyright (C) Andrew Harper
 *   SPDX-License-Identifier: MIT
 *
 *   A small Windows game
 *   Desktop Test Suite
 **********************************************************/

// What a game needs of Linux in a virtual machine, in one Windows program: Direct3D 11, which
// Proton draws through Vulkan, a window over the whole display, and a controller with rumble, which
// Windows' programs reach by XInput. It is built by hand, in Debian, for 64-bit and 32-bit Windows;
// see services/vms.md#testing-games.
//
//   gametest.exe [SECONDS]   prints the display adapter and size, each change of the controller,
//   and
//                            the frames drawn each second, until Escape or SECONDS have passed, to
//                            gametest.log where it has no output
//
// It shows a square that the left stick moves and one that the right does, a bar for each trigger,
// and a square for each button held. A rumbles both motors, B the slow one and X the fast one.

#define COBJMACROS
#define INITGUID
#include <d3d11_1.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <xinput.h>

static ID3D11DeviceContext1 *context;
static ID3D11RenderTargetView *target;

// Every shape is a rectangle cleared to a color, so there is no shader to compile.
static void fill(int x, int y, int width, int height, float red, float green, float blue) {
  const float color[4] = {red, green, blue, 1};
  const D3D11_RECT rectangle = {x, y, x + width, y + height};
  ID3D11DeviceContext1_ClearView(context, (ID3D11View *)target, color, &rectangle, 1);
}

static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM first, LPARAM second) {
  if ((message == WM_DESTROY) || ((message == WM_KEYDOWN) && (first == VK_ESCAPE))) {
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcA(window, message, first, second);
}

static int fail(const char *what, HRESULT error) {
  printf("gametest: %s failed (%#lx).\n", what, (unsigned long)error);
  return 1;
}

static void show(const XINPUT_GAMEPAD *pad, int width, int height) {
  const int size = height / 12;
  const int reach = height / 5;
  const struct {
    int x, y;
    float red, green, blue;
  } sticks[2] = {{pad->sThumbLX, pad->sThumbLY, 0.2f, 0.7f, 1},
                 {pad->sThumbRX, pad->sThumbRY, 1, 0.7f, 0.2f}};
  for (int index = 0; index < 2; ++index) {
    const int x = width * (index ? 3 : 1) / 4;
    const int y = height / 2;
    fill(x - reach, y - reach, reach * 2, reach * 2, 0.12f, 0.12f, 0.18f);
    fill(x + sticks[index].x * reach / 32768 - size / 2,
         y - sticks[index].y * reach / 32768 - size / 2, size, size, sticks[index].red,
         sticks[index].green, sticks[index].blue);
    const int pulled = index ? pad->bRightTrigger : pad->bLeftTrigger;
    fill(x - reach, y + reach + size / 4, reach * 2 * pulled / 255, size / 4, sticks[index].red,
         sticks[index].green, sticks[index].blue);
  }
  for (int button = 0; button < 16; ++button) {
    const float lit = (pad->wButtons & (1 << button)) ? 1 : 0.15f;
    fill(size + button * (width - size * 2) / 16, size, size / 2, size / 2, lit, lit, 0.15f);
  }
}

int main(int count, char *arguments[]) {
  const double limit = (count > 1) ? atof(arguments[1]) : 0;
  // Proton starts a program with no output.
  if (_fileno(stdout) < 0) {
    freopen("gametest.log", "w", stdout);
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  SetProcessDPIAware();
  const int width = GetSystemMetrics(SM_CXSCREEN);
  const int height = GetSystemMetrics(SM_CYSCREEN);
  const WNDCLASSA kind = {
      .lpfnWndProc = procedure, .lpszClassName = "gametest", .hInstance = GetModuleHandleA(NULL)};
  RegisterClassA(&kind);
  HWND window = CreateWindowExA(0, "gametest", "gametest", WS_POPUP | WS_VISIBLE, 0, 0, width,
                                height, NULL, NULL, kind.hInstance, NULL);
  if (!window) {
    return fail("CreateWindow", (HRESULT)GetLastError());
  }
  SetForegroundWindow(window);

  ID3D11Device *device = NULL;
  ID3D11DeviceContext *immediate = NULL;
  IDXGISwapChain *chain = NULL;
  const DXGI_SWAP_CHAIN_DESC description = {
      .BufferDesc = {.Width = width, .Height = height, .Format = DXGI_FORMAT_B8G8R8A8_UNORM},
      .SampleDesc = {.Count = 1},
      .BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
      .BufferCount = 2,
      .OutputWindow = window,
      .Windowed = TRUE,
      .SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
  };
  HRESULT error = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0,
                                                D3D11_SDK_VERSION, &description, &chain, &device,
                                                NULL, &immediate);
  if (FAILED(error)) {
    return fail("D3D11CreateDeviceAndSwapChain", error);
  }
  error =
      ID3D11DeviceContext_QueryInterface(immediate, &IID_ID3D11DeviceContext1, (void **)&context);
  if (FAILED(error)) {
    return fail("ID3D11DeviceContext1", error);
  }
  IDXGIDevice *graphics = NULL;
  IDXGIAdapter *adapter = NULL;
  DXGI_ADAPTER_DESC adapted = {0};
  if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&graphics)) &&
      SUCCEEDED(IDXGIDevice_GetAdapter(graphics, &adapter))) {
    IDXGIAdapter_GetDesc(adapter, &adapted);
  }
  printf("gametest: %d-bit, %ls, %dx%d\n", (int)sizeof(void *) * 8, adapted.Description, width,
         height);

  LARGE_INTEGER frequency, started, counted, now;
  QueryPerformanceFrequency(&frequency);
  QueryPerformanceCounter(&started);
  counted = started;
  int frames = 0;
  BOOL connected = FALSE;
  XINPUT_STATE last = {0};
  for (;;) {
    MSG message;
    while (PeekMessageA(&message, NULL, 0, 0, PM_REMOVE)) {
      if (message.message == WM_QUIT) {
        return 0;
      }
      TranslateMessage(&message);
      DispatchMessageA(&message);
    }

    XINPUT_STATE state = {0};
    const BOOL present = XInputGetState(0, &state) == ERROR_SUCCESS;
    if (present != connected) {
      printf("controller: %s\n", present ? "connected" : "gone");
    }
    const XINPUT_GAMEPAD pad = state.Gamepad;
    if (present && (!connected || memcmp(&pad, &last.Gamepad, sizeof(pad)))) {
      printf("controller: buttons %04x, left %d %d, right %d %d, triggers %d %d\n", pad.wButtons,
             pad.sThumbLX, pad.sThumbLY, pad.sThumbRX, pad.sThumbRY, pad.bLeftTrigger,
             pad.bRightTrigger);
      const WORD slow = (pad.wButtons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B)) ? 0xc000 : 0;
      const WORD fast = (pad.wButtons & (XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_X)) ? 0xc000 : 0;
      XINPUT_VIBRATION rumble = {slow, fast};
      XInputSetState(0, &rumble);
    }
    connected = present;
    last = state;

    // A flip has another buffer be the one drawn in.
    ID3D11Texture2D *buffer = NULL;
    IDXGISwapChain_GetBuffer(chain, 0, &IID_ID3D11Texture2D, (void **)&buffer);
    error = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)buffer, NULL, &target);
    if (FAILED(error)) {
      return fail("CreateRenderTargetView", error);
    }
    const float background[4] = {0.05f, 0.05f, present ? 0.1f : 0.05f, 1};
    ID3D11DeviceContext1_ClearRenderTargetView(context, target, background);
    if (present) {
      show(&pad, width, height);
    }
    ID3D11RenderTargetView_Release(target);
    ID3D11Texture2D_Release(buffer);
    error = IDXGISwapChain_Present(chain, 1, 0);
    if (FAILED(error)) {
      return fail("Present", error);
    }

    ++frames;
    QueryPerformanceCounter(&now);
    const double passed = (double)(now.QuadPart - counted.QuadPart) / (double)frequency.QuadPart;
    if (passed >= 1) {
      printf("%.1f frames a second\n", frames / passed);
      frames = 0;
      counted = now;
    }
    if (limit &&
        ((double)(now.QuadPart - started.QuadPart) / (double)frequency.QuadPart >= limit)) {
      return 0;
    }
  }
}
