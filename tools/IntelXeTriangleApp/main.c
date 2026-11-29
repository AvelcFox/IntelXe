#include <IOKit/IOKitLib.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
    uint32_t color;
} XeBlitRect;

enum {
    kIntelXeSelectorSubmitBlitBatch = 0,
    kIntelXeSelectorGetInfo         = 1,
    kIntelXeSelectorSetDisplayMode  = 2,
    kIntelXeSelectorSubmitAndFlip   = 3
};

static volatile sig_atomic_t gRunning = 1;

static void onSignal(int sig) {
    (void)sig;
    gRunning = 0;
}

static uint32_t packRgb(float r, float g, float b) {
    int ri = (int)(r * 255.0f);
    int gi = (int)(g * 255.0f);
    int bi = (int)(b * 255.0f);
    if (ri < 0) ri = 0; if (ri > 255) ri = 255;
    if (gi < 0) gi = 0; if (gi > 255) gi = 255;
    if (bi < 0) bi = 0; if (bi > 255) bi = 255;
    return ((uint32_t)ri << 16) | ((uint32_t)gi << 8) | (uint32_t)bi;
}

typedef struct {
    float x, y;
    float r, g, b;
} Vtx2D;

static void sortVerticesByY(Vtx2D v[3]) {
    for (int i = 0; i < 2; ++i) {
        for (int j = i + 1; j < 3; ++j) {
            if (v[j].y < v[i].y) {
                Vtx2D tmp = v[i];
                v[i] = v[j];
                v[j] = tmp;
            }
        }
    }
}

int main(int argc, char **argv) {
    int maxFrames = 600; // Default 10 seconds at 60 FPS (pass 0 for infinite until Ctrl+C)
    int restoreOnExit = 1;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--frames") == 0 && (i + 1) < argc) {
            maxFrames = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--no-restore") == 0) {
            restoreOnExit = 0;
        }
    }

    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);

    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IntelXePCI"));
    if (!svc) {
        fprintf(stderr, "[IntelXeTriangleApp] IntelXePCI service not found\n");
        return 1;
    }

    io_connect_t conn = IO_OBJECT_NULL;
    kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &conn);
    IOObjectRelease(svc);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "[IntelXeTriangleApp] IOServiceOpen failed: 0x%x\n", kr);
        return 1;
    }

    uint64_t info[5] = {0};
    uint32_t infoCnt = 5;
    kr = IOConnectCallScalarMethod(conn, kIntelXeSelectorGetInfo, NULL, 0, info, &infoCnt);
    if (kr != KERN_SUCCESS) {
        fprintf(stderr, "[IntelXeTriangleApp] GetInfo failed: 0x%x\n", kr);
        IOServiceClose(conn);
        return 1;
    }
    printf("[IntelXeTriangleApp] Connected! FB=%llux%llu stride=%llu ggtt=0x%llx submits=%llu\n",
           (unsigned long long)info[0], (unsigned long long)info[1],
           (unsigned long long)info[2], (unsigned long long)info[3],
           (unsigned long long)info[4]);

    // Switch display to IntelXe GPU surface
    uint64_t showGpu = 1;
    IOConnectCallScalarMethod(conn, kIntelXeSelectorSetDisplayMode, &showGpu, 1, NULL, NULL);

    // Clear BOTH front and back 1920x1080 buffers to deep midnight blue via BCS0 + flip
    XeBlitRect clearFull = {0, 0, 1920, 1080, 0x000C1220U};
    IOConnectCallStructMethod(conn, kIntelXeSelectorSubmitAndFlip,
                              &clearFull, sizeof(clearFull), NULL, NULL);
    IOConnectCallStructMethod(conn, kIntelXeSelectorSubmitAndFlip,
                              &clearFull, sizeof(clearFull), NULL, NULL);

    XeBlitRect batch[500];
    const float cx = 960.0f;
    const float cy = 540.0f;
    const float radius = 340.0f;
    const uint16_t boxX1 = 560, boxY1 = 140, boxX2 = 1360, boxY2 = 940;

    int frame = 0;
    while (gRunning && (maxFrames == 0 || frame < maxFrames)) {
        const float angle = (float)frame * 0.045f;
        const float tilt  = 0.55f * sinf(angle * 0.7f);

        // 3 vertices of a 3D spinning RGB triangle
        const float baseAngles[3] = {0.0f, 2.0943951f, 4.1887902f};
        const float colors[3][3] = {
            {1.0f, 0.2f, 0.25f}, // Red
            {0.15f, 0.95f, 0.45f}, // Green
            {0.2f, 0.55f, 1.0f}  // Blue
        };

        Vtx2D v[3];
        for (int i = 0; i < 3; ++i) {
            float a = baseAngles[i] + angle;
            float x3 = cosf(a) * radius;
            float y3 = sinf(a) * radius;
            float z3 = x3 * sinf(tilt);
            float xr = x3 * cosf(tilt);
            float persp = 900.0f / (900.0f - z3);
            v[i].x = cx + xr * persp;
            v[i].y = cy + y3 * persp;
            v[i].r = colors[i][0];
            v[i].g = colors[i][1];
            v[i].b = colors[i][2];
        }
        sortVerticesByY(v);

        uint32_t n = 0;
        // Clear animation bounding box on GPU
        batch[n++] = (XeBlitRect){boxX1, boxY1, boxX2, boxY2, 0x000C1220U};

        int yStart = (int)v[0].y;
        int yEnd   = (int)v[2].y;
        if (yStart < boxY1) yStart = boxY1;
        if (yEnd > boxY2 - 2) yEnd = boxY2 - 2;

        const float totalH = (v[2].y - v[0].y > 1.0f) ? (v[2].y - v[0].y) : 1.0f;
        const float upperH = (v[1].y - v[0].y > 1.0f) ? (v[1].y - v[0].y) : 1.0f;
        const float lowerH = (v[2].y - v[1].y > 1.0f) ? (v[2].y - v[1].y) : 1.0f;

        // Rasterize triangle into 2px-tall hardware XY_COLOR_BLT scanlines
        for (int y = yStart; y < yEnd && n < 498U; y += 2) {
            float yf = (float)y + 0.5f;
            float tLong = (yf - v[0].y) / totalH;
            if (tLong < 0.0f) tLong = 0.0f;
            if (tLong > 1.0f) tLong = 1.0f;
            float xA = v[0].x + (v[2].x - v[0].x) * tLong;
            float rA = v[0].r + (v[2].r - v[0].r) * tLong;
            float gA = v[0].g + (v[2].g - v[0].g) * tLong;
            float bA = v[0].b + (v[2].b - v[0].b) * tLong;

            float xB, rB, gB, bB;
            if (yf < v[1].y) {
                float t = (yf - v[0].y) / upperH;
                if (t < 0.0f) t = 0.0f; if (t > 1.0f) t = 1.0f;
                xB = v[0].x + (v[1].x - v[0].x) * t;
                rB = v[0].r + (v[1].r - v[0].r) * t;
                gB = v[0].g + (v[1].g - v[0].g) * t;
                bB = v[0].b + (v[1].b - v[0].b) * t;
            } else {
                float t = (yf - v[1].y) / lowerH;
                if (t < 0.0f) t = 0.0f; if (t > 1.0f) t = 1.0f;
                xB = v[1].x + (v[2].x - v[1].x) * t;
                rB = v[1].r + (v[2].r - v[1].r) * t;
                gB = v[1].g + (v[2].g - v[1].g) * t;
                bB = v[1].b + (v[2].b - v[1].b) * t;
            }

            if (xA > xB) {
                float tx = xA; xA = xB; xB = tx;
            }
            int ix1 = (int)xA;
            int ix2 = (int)xB;
            if (ix1 < boxX1) ix1 = boxX1;
            if (ix2 > boxX2) ix2 = boxX2;
            if (ix2 > ix1) {
                uint32_t col = packRgb((rA + rB) * 0.5f, (gA + gB) * 0.5f, (bA + bB) * 0.5f);
                batch[n++] = (XeBlitRect){(uint16_t)ix1, (uint16_t)y, (uint16_t)ix2, (uint16_t)(y + 2), col};
            }
        }

        kr = IOConnectCallStructMethod(conn, kIntelXeSelectorSubmitAndFlip,
                                       batch, n * sizeof(XeBlitRect), NULL, NULL);
        if (kr != KERN_SUCCESS) {
            fprintf(stderr, "[IntelXeTriangleApp] SubmitAndFlip failed at frame %d: 0x%x\n", frame, kr);
            break;
        }

        ++frame;
    }

    printf("[IntelXeTriangleApp] Rendered %d GPU frames!\n", frame);
    if (restoreOnExit) {
        uint64_t showGop = 0;
        IOConnectCallScalarMethod(conn, kIntelXeSelectorSetDisplayMode, &showGop, 1, NULL, NULL);
        printf("[IntelXeTriangleApp] Restored macOS desktop scanout.\n");
    }

    IOServiceClose(conn);
    return 0;
}
