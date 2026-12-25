// SPDX-License-Identifier: GPL-3.0-or-later
// A tiny OpenFX plugin for the host tests (tests/ofx/test_ofx.cpp): a gain / invert filter with
// one parameter of several kinds. Written against the OFX C API only, like any third-party plugin.
// Built three times: the plain plugin, one that aborts while loading (KK_OFX_CRASH) and one that
// never returns from loading (KK_OFX_HANG).
#ifdef _WIN32
#define KK_TEST_EXPORT __declspec(dllexport)
#else
#define KK_TEST_EXPORT __attribute__((visibility("default")))
#endif
#include "ofxCore.h"
#include "ofxImageEffect.h"
#include "ofxInteract.h"
#include "ofxMultiThread.h"
#include "ofxParam.h"
#include "ofxProperty.h"

#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <thread>
#include <unistd.h>
#ifndef _WIN32
#include <dlfcn.h>
#endif

namespace {

OfxHost* g_host = nullptr;
const OfxPropertySuiteV1* g_prop = nullptr;
const OfxImageEffectSuiteV1* g_effect = nullptr;
const OfxParameterSuiteV1* g_param = nullptr;
const OfxMultiThreadSuiteV1* g_thread = nullptr;

std::mutex g_statsMutex;
std::set<std::thread::id> g_threads;
std::atomic<int> g_renders {0};
std::atomic<int> g_identity {0};
std::atomic<int> g_changed {0};
double g_lastScale = 0;
int g_lastWidth = 0;
double g_lastTime = -1;

struct Instance
{
    OfxParamHandle gain = nullptr, invert = nullptr, mode = nullptr, offset = nullptr,
                   tint = nullptr, steps = nullptr;
    OfxImageClipHandle source = nullptr, output = nullptr;
};

void defineParams(OfxImageEffectHandle effect)
{
    OfxParamSetHandle set;
    g_effect->getParamSet(effect, &set);
    OfxPropertySetHandle p;
    g_param->paramDefine(set, kOfxParamTypeDouble, "gain", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Gain");
    g_prop->propSetString(p, kOfxParamPropHint, 0, "Multiplies the colour");
    g_prop->propSetDouble(p, kOfxParamPropDefault, 0, 1.0);
    g_prop->propSetDouble(p, kOfxParamPropMin, 0, 0.0);
    g_prop->propSetDouble(p, kOfxParamPropMax, 0, 10.0);
    g_prop->propSetDouble(p, kOfxParamPropDisplayMin, 0, 0.0);
    g_prop->propSetDouble(p, kOfxParamPropDisplayMax, 0, 4.0);
    g_prop->propSetInt(p, kOfxParamPropAnimates, 0, 1);

    g_param->paramDefine(set, kOfxParamTypeBoolean, "invert", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Invert");
    g_prop->propSetInt(p, kOfxParamPropDefault, 0, 0);

    g_param->paramDefine(set, kOfxParamTypeChoice, "mode", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Curve");
    g_prop->propSetString(p, kOfxParamPropChoiceOption, 0, "Linear");
    g_prop->propSetString(p, kOfxParamPropChoiceOption, 1, "Squared");
    g_prop->propSetInt(p, kOfxParamPropDefault, 0, 0);

    g_param->paramDefine(set, kOfxParamTypeDouble2D, "offset", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Offset");
    g_prop->propSetDouble(p, kOfxParamPropDefault, 0, 0.0);
    g_prop->propSetDouble(p, kOfxParamPropDefault, 1, 0.0);
    g_prop->propSetDouble(p, kOfxParamPropMin, 0, -1.0);
    g_prop->propSetDouble(p, kOfxParamPropMin, 1, -1.0);
    g_prop->propSetDouble(p, kOfxParamPropMax, 0, 1.0);
    g_prop->propSetDouble(p, kOfxParamPropMax, 1, 1.0);

    g_param->paramDefine(set, kOfxParamTypeRGB, "tint", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Tint");
    for (int k = 0; k < 3; ++k)
        g_prop->propSetDouble(p, kOfxParamPropDefault, k, 1.0);

    g_param->paramDefine(set, kOfxParamTypeInteger, "steps", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Steps");
    g_prop->propSetInt(p, kOfxParamPropDefault, 0, 1);
    g_prop->propSetInt(p, kOfxParamPropMin, 0, 1);
    g_prop->propSetInt(p, kOfxParamPropMax, 0, 8);

    g_param->paramDefine(set, kOfxParamTypeString, "note", &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Note");
    g_prop->propSetString(p, kOfxParamPropDefault, 0, "hello");
}

struct Values
{
    double gain, tint[3];
    int invert, mode;
};

Values valuesAt(Instance* inst, double time)
{
    Values v {};
    g_param->paramGetValueAtTime(inst->gain, time, &v.gain);
    g_param->paramGetValueAtTime(inst->invert, time, &v.invert);
    g_param->paramGetValueAtTime(inst->mode, time, &v.mode);
    g_param->paramGetValueAtTime(inst->tint, time, &v.tint[0], &v.tint[1], &v.tint[2]);
    return v;
}

struct Job
{
    const float* src;
    float* dst;
    int width, height, srcRow, dstRow; ///< row sizes in floats
    Values v;
};

void renderRows(unsigned threadIndex, unsigned threadMax, void* arg)
{
    {
        std::lock_guard<std::mutex> lock(g_statsMutex);
        g_threads.insert(std::this_thread::get_id());
    }
    auto* job = static_cast<Job*>(arg);
    const int y0 = int(std::int64_t(job->height) * threadIndex / threadMax);
    const int y1 = int(std::int64_t(job->height) * (threadIndex + 1) / threadMax);
    for (int y = y0; y < y1; ++y) {
        const float* s = job->src + std::int64_t(y) * job->srcRow;
        float* d = job->dst + std::int64_t(y) * job->dstRow;
        for (int x = 0; x < job->width; ++x, s += 4, d += 4) {
            const float a = s[3];
            for (int c = 0; c < 3; ++c) {
                double value = s[c] * job->v.gain * job->v.tint[c];
                if (job->v.mode == 1)
                    value = value * value;
                if (job->v.invert)
                    value = a - value;
                d[c] = float(value);
            }
            d[3] = a;
        }
    }
}

OfxStatus describe(OfxImageEffectHandle effect)
{
    OfxPropertySetHandle p;
    g_effect->getPropertySet(effect, &p);
    g_prop->propSetString(p, kOfxPropLabel, 0, "Kinoklip Test Gain");
    g_prop->propSetString(p, kOfxImageEffectPluginPropGrouping, 0, "Kinoklip Test");
    g_prop->propSetString(p, kOfxPropPluginDescription, 0, "Gain and invert, for the host tests");
    g_prop->propSetString(p, kOfxImageEffectPropSupportedContexts, 0, kOfxImageEffectContextFilter);
    g_prop->propSetString(p, kOfxImageEffectPropSupportedPixelDepths, 0, kOfxBitDepthFloat);
    g_prop->propSetString(
        p, kOfxImageEffectPluginRenderThreadSafety, 0, kOfxImageEffectRenderFullySafe);
    g_prop->propSetInt(p, kOfxImageEffectPropSupportsMultiResolution, 0, 1);
    g_prop->propSetInt(p, kOfxImageEffectPropSupportsTiles, 0, 0);
    return kOfxStatOK;
}

OfxStatus describeInContext(OfxImageEffectHandle effect)
{
    OfxPropertySetHandle p;
    g_effect->clipDefine(effect, kOfxImageEffectOutputClipName, &p);
    g_prop->propSetString(p, kOfxImageEffectPropSupportedComponents, 0, kOfxImageComponentRGBA);
    g_effect->clipDefine(effect, kOfxImageEffectSimpleSourceClipName, &p);
    g_prop->propSetString(p, kOfxImageEffectPropSupportedComponents, 0, kOfxImageComponentRGBA);
    defineParams(effect);
    return kOfxStatOK;
}

OfxStatus createInstance(OfxImageEffectHandle effect)
{
    auto* inst = new Instance;
    OfxParamSetHandle set;
    g_effect->getParamSet(effect, &set);
    g_param->paramGetHandle(set, "gain", &inst->gain, nullptr);
    g_param->paramGetHandle(set, "invert", &inst->invert, nullptr);
    g_param->paramGetHandle(set, "mode", &inst->mode, nullptr);
    g_param->paramGetHandle(set, "offset", &inst->offset, nullptr);
    g_param->paramGetHandle(set, "tint", &inst->tint, nullptr);
    g_param->paramGetHandle(set, "steps", &inst->steps, nullptr);
    g_effect->clipGetHandle(effect, kOfxImageEffectSimpleSourceClipName, &inst->source, nullptr);
    g_effect->clipGetHandle(effect, kOfxImageEffectOutputClipName, &inst->output, nullptr);
    OfxPropertySetHandle p;
    g_effect->getPropertySet(effect, &p);
    g_prop->propSetPointer(p, kOfxPropInstanceData, 0, inst);
    return kOfxStatOK;
}

Instance* instanceOf(OfxImageEffectHandle effect)
{
    OfxPropertySetHandle p;
    g_effect->getPropertySet(effect, &p);
    void* data = nullptr;
    g_prop->propGetPointer(p, kOfxPropInstanceData, 0, &data);
    return static_cast<Instance*>(data);
}

OfxStatus isIdentity(OfxImageEffectHandle effect, OfxPropertySetHandle in, OfxPropertySetHandle out)
{
    double time = 0;
    g_prop->propGetDouble(in, kOfxPropTime, 0, &time);
    const Values v = valuesAt(instanceOf(effect), time);
    ++g_identity;
    if (v.gain == 1.0 && !v.invert && v.mode == 0 && v.tint[0] == 1.0 && v.tint[1] == 1.0
        && v.tint[2] == 1.0) {
        g_prop->propSetString(out, kOfxPropName, 0, kOfxImageEffectSimpleSourceClipName);
        g_prop->propSetDouble(out, kOfxPropTime, 0, time);
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

// Steps above 1 make the output larger than the source: 10 pixels more on every side per step
// (like a blur that spreads past the edge of the clip).
OfxStatus regionOfDefinition(OfxImageEffectHandle effect, OfxPropertySetHandle out)
{
    Instance* inst = instanceOf(effect);
    int steps = 1;
    g_param->paramGetValue(inst->steps, &steps);
    if (steps <= 1)
        return kOfxStatReplyDefault;
    OfxPropertySetHandle props;
    g_effect->getPropertySet(effect, &props);
    double size[2] = {0, 0};
    g_prop->propGetDoubleN(props, kOfxImageEffectPropProjectSize, 2, size);
    const double grow = 10.0 * (steps - 1);
    g_prop->propSetDouble(out, kOfxImageEffectPropRegionOfDefinition, 0, -grow);
    g_prop->propSetDouble(out, kOfxImageEffectPropRegionOfDefinition, 1, -grow);
    g_prop->propSetDouble(out, kOfxImageEffectPropRegionOfDefinition, 2, size[0] + grow);
    g_prop->propSetDouble(out, kOfxImageEffectPropRegionOfDefinition, 3, size[1] + grow);
    return kOfxStatOK;
}

OfxStatus render(OfxImageEffectHandle effect, OfxPropertySetHandle in)
{
    Instance* inst = instanceOf(effect);
    double time = 0;
    double scale[2] = {1, 1};
    int window[4] = {0, 0, 0, 0};
    g_prop->propGetDouble(in, kOfxPropTime, 0, &time);
    g_prop->propGetDoubleN(in, kOfxImageEffectPropRenderScale, 2, scale);
    g_prop->propGetIntN(in, kOfxImageEffectPropRenderWindow, 4, window);
    OfxPropertySetHandle src = nullptr, dst = nullptr;
    if (g_effect->clipGetImage(inst->source, time, nullptr, &src) != kOfxStatOK)
        return kOfxStatFailed;
    if (g_effect->clipGetImage(inst->output, time, nullptr, &dst) != kOfxStatOK) {
        g_effect->clipReleaseImage(src);
        return kOfxStatFailed;
    }
    void *sp = nullptr, *dp = nullptr;
    int sRow = 0, dRow = 0;
    int sb[4], db[4];
    g_prop->propGetPointer(src, kOfxImagePropData, 0, &sp);
    g_prop->propGetPointer(dst, kOfxImagePropData, 0, &dp);
    g_prop->propGetInt(src, kOfxImagePropRowBytes, 0, &sRow);
    g_prop->propGetInt(dst, kOfxImagePropRowBytes, 0, &dRow);
    g_prop->propGetIntN(src, kOfxImagePropBounds, 4, sb);
    g_prop->propGetIntN(dst, kOfxImagePropBounds, 4, db);
    Job job;
    job.src = static_cast<const float*>(sp) + std::int64_t(window[1] - sb[1]) * (sRow / 4)
        + std::int64_t(window[0] - sb[0]) * 4;
    job.dst = static_cast<float*>(dp) + std::int64_t(window[1] - db[1]) * (dRow / 4)
        + std::int64_t(window[0] - db[0]) * 4;
    job.width = window[2] - window[0];
    job.height = window[3] - window[1];
    job.srcRow = sRow / 4;
    job.dstRow = dRow / 4;
    job.v = valuesAt(inst, time);
    unsigned cpus = 1;
    g_thread->multiThreadNumCPUs(&cpus);
    g_thread->multiThread(renderRows, std::min<unsigned>(cpus, 4), &job);
    {
        std::lock_guard<std::mutex> lock(g_statsMutex);
        g_lastScale = scale[0];
        g_lastWidth = job.width;
        g_lastTime = time;
    }
    ++g_renders;
    g_effect->clipReleaseImage(src);
    g_effect->clipReleaseImage(dst);
    return kOfxStatOK;
}

#ifdef KK_OFX_TRANSITION
// The Transition context: SourceFrom and SourceTo mixed by the "Transition" parameter (0..1).
struct TransitionInstance
{
    OfxParamHandle progress = nullptr;
    OfxImageClipHandle from = nullptr, to = nullptr, output = nullptr;
};

OfxStatus transitionMain(const char* action, OfxImageEffectHandle effect, OfxPropertySetHandle in)
{
    OfxPropertySetHandle p;
    g_effect->getPropertySet(effect, &p);
    if (!std::strcmp(action, kOfxActionDescribe)) {
        g_prop->propSetString(p, kOfxPropLabel, 0, "Kinoklip Test Dissolve");
        g_prop->propSetString(p, kOfxImageEffectPluginPropGrouping, 0, "Kinoklip Test");
        g_prop->propSetString(
            p, kOfxImageEffectPropSupportedContexts, 0, kOfxImageEffectContextTransition);
        g_prop->propSetString(p, kOfxImageEffectPropSupportedPixelDepths, 0, kOfxBitDepthFloat);
        g_prop->propSetString(
            p, kOfxImageEffectPluginRenderThreadSafety, 0, kOfxImageEffectRenderFullySafe);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        OfxPropertySetHandle c;
        for (const char* name : {kOfxImageEffectOutputClipName,
                 kOfxImageEffectTransitionSourceFromClipName,
                 kOfxImageEffectTransitionSourceToClipName}) {
            g_effect->clipDefine(effect, name, &c);
            g_prop->propSetString(c, kOfxImageEffectPropSupportedComponents, 0, kOfxImageComponentRGBA);
        }
        OfxParamSetHandle set;
        g_effect->getParamSet(effect, &set);
        OfxPropertySetHandle pp;
        g_param->paramDefine(set, kOfxParamTypeDouble, kOfxImageEffectTransitionParamName, &pp);
        g_prop->propSetDouble(pp, kOfxParamPropDefault, 0, 0.0);
        g_prop->propSetDouble(pp, kOfxParamPropMin, 0, 0.0);
        g_prop->propSetDouble(pp, kOfxParamPropMax, 0, 1.0);
        g_prop->propSetInt(pp, kOfxParamPropAnimates, 0, 1);
        g_param->paramDefine(set, kOfxParamTypeDouble, "softness", &pp);
        g_prop->propSetString(pp, kOfxPropLabel, 0, "Softness");
        g_prop->propSetDouble(pp, kOfxParamPropDefault, 0, 0.0);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionCreateInstance)) {
        auto* inst = new TransitionInstance;
        OfxParamSetHandle set;
        g_effect->getParamSet(effect, &set);
        g_param->paramGetHandle(set, kOfxImageEffectTransitionParamName, &inst->progress, nullptr);
        g_effect->clipGetHandle(effect, kOfxImageEffectTransitionSourceFromClipName, &inst->from, nullptr);
        g_effect->clipGetHandle(effect, kOfxImageEffectTransitionSourceToClipName, &inst->to, nullptr);
        g_effect->clipGetHandle(effect, kOfxImageEffectOutputClipName, &inst->output, nullptr);
        g_prop->propSetPointer(p, kOfxPropInstanceData, 0, inst);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
        void* data = nullptr;
        g_prop->propGetPointer(p, kOfxPropInstanceData, 0, &data);
        delete static_cast<TransitionInstance*>(data);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender)) {
        void* data = nullptr;
        g_prop->propGetPointer(p, kOfxPropInstanceData, 0, &data);
        auto* inst = static_cast<TransitionInstance*>(data);
        double time = 0, t = 0;
        int window[4] = {0, 0, 0, 0};
        g_prop->propGetDouble(in, kOfxPropTime, 0, &time);
        g_prop->propGetIntN(in, kOfxImageEffectPropRenderWindow, 4, window);
        g_param->paramGetValueAtTime(inst->progress, time, &t);
        OfxPropertySetHandle a = nullptr, b = nullptr, o = nullptr;
        if (g_effect->clipGetImage(inst->from, time, nullptr, &a) != kOfxStatOK
            || g_effect->clipGetImage(inst->to, time, nullptr, &b) != kOfxStatOK
            || g_effect->clipGetImage(inst->output, time, nullptr, &o) != kOfxStatOK)
            return kOfxStatFailed;
        void *ap = nullptr, *bp = nullptr, *op = nullptr;
        int row = 0;
        g_prop->propGetPointer(a, kOfxImagePropData, 0, &ap);
        g_prop->propGetPointer(b, kOfxImagePropData, 0, &bp);
        g_prop->propGetPointer(o, kOfxImagePropData, 0, &op);
        g_prop->propGetInt(o, kOfxImagePropRowBytes, 0, &row);
        const int width = window[2] - window[0], height = window[3] - window[1];
        for (int y = 0; y < height; ++y) {
            const float* fa = static_cast<const float*>(ap) + std::int64_t(y) * (row / 4);
            const float* fb = static_cast<const float*>(bp) + std::int64_t(y) * (row / 4);
            float* fo = static_cast<float*>(op) + std::int64_t(y) * (row / 4);
            for (int i = 0; i < width * 4; ++i)
                fo[i] = float(fa[i] * (1.0 - t) + fb[i] * t);
        }
        g_effect->clipReleaseImage(a);
        g_effect->clipReleaseImage(b);
        g_effect->clipReleaseImage(o);
        ++g_renders;
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}
#endif

#ifdef KK_OFX_MERGE
// The General context with a required second picture "A", an optional single-channel "Mask" and
// an overlay: Source mixed with A by the mask (half and half without one); the overlay is a square
// at "centre" that the pen drags.
const OfxInteractSuiteV1* g_interact = nullptr;
bool g_dragging = false;

OfxParamHandle centreOf(OfxImageEffectHandle effect)
{
    OfxParamSetHandle set;
    g_effect->getParamSet(effect, &set);
    OfxParamHandle h = nullptr;
    g_param->paramGetHandle(set, "centre", &h, nullptr);
    return h;
}

void drawSquare(double x, double y)
{
#ifndef _WIN32
    void* gl = dlopen("libGL.so.1", RTLD_NOW | RTLD_GLOBAL);
    if (!gl)
        return;
    auto begin = reinterpret_cast<void (*)(unsigned)>(dlsym(gl, "glBegin"));
    auto end = reinterpret_cast<void (*)()>(dlsym(gl, "glEnd"));
    auto vertex = reinterpret_cast<void (*)(double, double)>(dlsym(gl, "glVertex2d"));
    auto colour = reinterpret_cast<void (*)(float, float, float)>(dlsym(gl, "glColor3f"));
    if (!begin || !end || !vertex || !colour)
        return;
    colour(0.0f, 1.0f, 0.0f);
    begin(0x0007 /* GL_QUADS */);
    vertex(x - 6, y - 6);
    vertex(x + 6, y - 6);
    vertex(x + 6, y + 6);
    vertex(x - 6, y + 6);
    end();
#endif
}

OfxStatus interactMain(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle)
{
    if (!std::strcmp(action, kOfxActionDescribe) || !std::strcmp(action, kOfxActionCreateInstance)
        || !std::strcmp(action, kOfxActionDestroyInstance))
        return kOfxStatOK;
    OfxPropertySetHandle props = nullptr;
    auto it = reinterpret_cast<OfxInteractHandle>(const_cast<void*>(handle));
    g_interact->interactGetPropertySet(it, &props);
    void* effect = nullptr;
    g_prop->propGetPointer(props, kOfxPropEffectInstance, 0, &effect);
    OfxParamHandle centre = centreOf(static_cast<OfxImageEffectHandle>(effect));
    double x = 0, y = 0;
    g_param->paramGetValue(centre, &x, &y);
    if (!std::strcmp(action, kOfxInteractActionDraw)) {
        drawSquare(x, y);
        return kOfxStatOK;
    }
    double pen[2] = {0, 0};
    g_prop->propGetDoubleN(in, kOfxInteractPropPenPosition, 2, pen);
    if (!std::strcmp(action, kOfxInteractActionPenDown)) {
        g_dragging = std::fabs(pen[0] - x) < 10 && std::fabs(pen[1] - y) < 10;
        return g_dragging ? kOfxStatOK : kOfxStatReplyDefault;
    }
    if (!std::strcmp(action, kOfxInteractActionPenMotion) && g_dragging) {
        g_param->paramSetValue(centre, pen[0], pen[1]);
        g_interact->interactRedraw(it);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxInteractActionPenUp) && g_dragging) {
        g_dragging = false;
        return kOfxStatOK;
    }
    return kOfxStatReplyDefault;
}

OfxStatus mergeRender(OfxImageEffectHandle effect, OfxPropertySetHandle in)
{
    double time = 0;
    int window[4] = {0, 0, 0, 0};
    g_prop->propGetDouble(in, kOfxPropTime, 0, &time);
    g_prop->propGetIntN(in, kOfxImageEffectPropRenderWindow, 4, window);
    const int width = window[2] - window[0], height = window[3] - window[1];
    const char* names[4] = {kOfxImageEffectSimpleSourceClipName, "A", "Mask", kOfxImageEffectOutputClipName};
    OfxPropertySetHandle image[4] = {};
    float* data[4] = {};
    int row[4] = {};
    for (int k = 0; k < 4; ++k) {
        OfxImageClipHandle clip = nullptr;
        OfxPropertySetHandle clipProps = nullptr;
        g_effect->clipGetHandle(effect, names[k], &clip, &clipProps);
        int connected = 0;
        g_prop->propGetInt(clipProps, kOfxImageClipPropConnected, 0, &connected);
        if (!connected || g_effect->clipGetImage(clip, time, nullptr, &image[k]) != kOfxStatOK)
            continue;
        void* p = nullptr;
        g_prop->propGetPointer(image[k], kOfxImagePropData, 0, &p);
        g_prop->propGetInt(image[k], kOfxImagePropRowBytes, 0, &row[k]);
        data[k] = static_cast<float*>(p);
    }
    const OfxStatus result = data[0] && data[1] && data[3] ? kOfxStatOK : kOfxStatFailed;
    for (int y = 0; result == kOfxStatOK && y < height; ++y) {
        const auto line = [&](int k) { return data[k] + std::int64_t(y) * (row[k] / 4); };
        for (int x = 0; x < width; ++x) {
            const float m = data[2] ? line(2)[x] : 0.5f;
            for (int c = 0; c < 4; ++c)
                line(3)[x * 4 + c] = line(0)[x * 4 + c] * (1 - m) + line(1)[x * 4 + c] * m;
        }
    }
    for (OfxPropertySetHandle h : image) {
        if (h)
            g_effect->clipReleaseImage(h);
    }
    return result;
}

OfxStatus mergeMain(const char* action, OfxImageEffectHandle effect, OfxPropertySetHandle in)
{
    OfxPropertySetHandle p = nullptr;
    if (!std::strcmp(action, kOfxActionDescribe)) {
        g_effect->getPropertySet(effect, &p);
        g_prop->propSetString(p, kOfxPropLabel, 0, "Kinoklip Test Merge");
        g_prop->propSetString(p, kOfxImageEffectPluginPropGrouping, 0, "Kinoklip Test");
        g_prop->propSetString(p, kOfxImageEffectPropSupportedContexts, 0, kOfxImageEffectContextGeneral);
        g_prop->propSetString(p, kOfxImageEffectPropSupportedPixelDepths, 0, kOfxBitDepthFloat);
        g_prop->propSetPointer(p, kOfxImageEffectPluginPropOverlayInteractV1, 0,
            reinterpret_cast<void*>(interactMain));
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext)) {
        for (const char* name : {"A", kOfxImageEffectSimpleSourceClipName, "Mask", kOfxImageEffectOutputClipName}) {
            g_effect->clipDefine(effect, name, &p);
            const bool mask = !std::strcmp(name, "Mask");
            g_prop->propSetString(p, kOfxImageEffectPropSupportedComponents, 0,
                mask ? kOfxImageComponentAlpha : kOfxImageComponentRGBA);
            g_prop->propSetInt(p, kOfxImageClipPropOptional, 0, mask ? 1 : 0);
            g_prop->propSetInt(p, kOfxImageClipPropIsMask, 0, mask ? 1 : 0);
        }
        OfxParamSetHandle set;
        g_effect->getParamSet(effect, &set);
        g_param->paramDefine(set, kOfxParamTypeDouble2D, "centre", &p);
        g_prop->propSetString(p, kOfxPropLabel, 0, "Centre");
        g_prop->propSetString(p, kOfxParamPropDoubleType, 0, kOfxParamDoubleTypeXYAbsolute);
        g_prop->propSetString(p, kOfxParamPropDefaultCoordinateSystem, 0, kOfxParamCoordinatesNormalised);
        g_prop->propSetDouble(p, kOfxParamPropDefault, 0, 0.5);
        g_prop->propSetDouble(p, kOfxParamPropDefault, 1, 0.5);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionRender))
        return mergeRender(effect, in);
    return kOfxStatReplyDefault;
}
#endif

OfxStatus mainEntry(const char* action, const void* handle, OfxPropertySetHandle in, OfxPropertySetHandle out)
{
#ifdef KK_OFX_TRANSITION
    if (std::strcmp(action, kOfxActionLoad))
        return transitionMain(action, reinterpret_cast<OfxImageEffectHandle>(const_cast<void*>(handle)), in);
#endif
#ifdef KK_OFX_MERGE
    if (std::strcmp(action, kOfxActionLoad))
        return mergeMain(action, reinterpret_cast<OfxImageEffectHandle>(const_cast<void*>(handle)), in);
#endif
    auto effect = reinterpret_cast<OfxImageEffectHandle>(const_cast<void*>(handle));
    if (!std::strcmp(action, kOfxActionLoad)) {
#ifdef KK_OFX_CRASH
        std::abort();
#endif
#ifdef KK_OFX_HANG
        for (;;)
            ::sleep(1);
#endif
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionDescribe))
        return describe(effect);
    if (!std::strcmp(action, kOfxImageEffectActionDescribeInContext))
        return describeInContext(effect);
    if (!std::strcmp(action, kOfxActionCreateInstance))
        return createInstance(effect);
    if (!std::strcmp(action, kOfxActionDestroyInstance)) {
        delete instanceOf(effect);
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxActionInstanceChanged)) {
        ++g_changed;
        return kOfxStatOK;
    }
    if (!std::strcmp(action, kOfxImageEffectActionIsIdentity))
        return isIdentity(effect, in, out);
    if (!std::strcmp(action, kOfxImageEffectActionGetRegionOfDefinition))
        return regionOfDefinition(effect, out);
    if (!std::strcmp(action, kOfxImageEffectActionRender))
        return render(effect, in);
    return kOfxStatReplyDefault;
}

void setHost(OfxHost* host)
{
    g_host = host;
    g_prop = static_cast<const OfxPropertySuiteV1*>(host->fetchSuite(host->host, kOfxPropertySuite, 1));
    g_effect = static_cast<const OfxImageEffectSuiteV1*>(
        host->fetchSuite(host->host, kOfxImageEffectSuite, 1));
    g_param = static_cast<const OfxParameterSuiteV1*>(host->fetchSuite(host->host, kOfxParameterSuite, 1));
    g_thread = static_cast<const OfxMultiThreadSuiteV1*>(
        host->fetchSuite(host->host, kOfxMultiThreadSuite, 1));
#ifdef KK_OFX_MERGE
    g_interact = static_cast<const OfxInteractSuiteV1*>(
        host->fetchSuite(host->host, kOfxInteractSuite, 1));
#endif
}

#if defined(KK_OFX_MERGE)
OfxPlugin g_plugin = {kOfxImageEffectPluginApi, 1, "org.kinoklip.test.Merge", 1, 0, setHost, mainEntry};
#elif defined(KK_OFX_TRANSITION)
OfxPlugin g_plugin = {kOfxImageEffectPluginApi, 1, "org.kinoklip.test.Dissolve", 1, 0, setHost, mainEntry};
#else
OfxPlugin g_plugin = {kOfxImageEffectPluginApi, 1, "org.kinoklip.test.Gain", 1, 2, setHost, mainEntry};
#endif

} // namespace

extern "C" {

KK_TEST_EXPORT int OfxGetNumberOfPlugins(void)
{
    return 1;
}

KK_TEST_EXPORT OfxPlugin* OfxGetPlugin(int nth)
{
    return nth == 0 ? &g_plugin : nullptr;
}

KK_TEST_EXPORT int kkTestThreadsUsed()
{
    std::lock_guard<std::mutex> lock(g_statsMutex);
    return int(g_threads.size());
}
KK_TEST_EXPORT int kkTestRenderCount()
{
    return g_renders.load();
}
KK_TEST_EXPORT int kkTestIdentityCount()
{
    return g_identity.load();
}
KK_TEST_EXPORT int kkTestChangedCount()
{
    return g_changed.load();
}
KK_TEST_EXPORT double kkTestLastScale()
{
    std::lock_guard<std::mutex> lock(g_statsMutex);
    return g_lastScale;
}
KK_TEST_EXPORT int kkTestLastWidth()
{
    std::lock_guard<std::mutex> lock(g_statsMutex);
    return g_lastWidth;
}
}
