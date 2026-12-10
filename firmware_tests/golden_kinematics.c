/*
 * golden_kinematics.c — host-compilable golden test for the analytic stroke kinematics.
 * =====================================================================================
 * This is TEST infrastructure, not product firmware (it lives outside tempo_trainer/ and
 * is not part of the gated `arduino-cli` build). It ports the current per-segment position
 * math of `runStroke` / `runStrokeFull` (tempo_trainer.ino) into a PURE `positionAt(u, p)`
 * and verifies, by RUNNING on the dev machine, that:
 *   (1) the analytic head position hits the intended waypoints at each segment boundary
 *       (center, +reach, strip ends, amber) to float precision,
 *   (2) it is continuous across every boundary (no phase jump — the plan's §4.5 requirement),
 *   (3) it is the stateless function of (u, params) the sync design (TEMPO_SYNC_PLAN.md §3.2)
 *       depends on — same u ⇒ same position, no history.
 * This is the golden reference the Phase-1 renderer refactor must keep matching (plan §11).
 *
 * Build & run:  cc -O2 -o /tmp/golden firmware_tests/golden_kinematics.c -lm && /tmp/golden
 */

#include <stdio.h>
#include <math.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NUM_LEDS 144
static const float CENTER = (NUM_LEDS - 1) / 2.0f;   // 71.5
static const int   HALF   = (NUM_LEDS - 1) / 2;      // 71

/* Mirror of tempo_trainer.ino Profile (only the fields positionAt needs). */
typedef struct {
    unsigned backswingMs, downswingMs;
    int      reachLeds;      /* amp */
    unsigned topHoldMs;
    int      release;        /* 0..100 */
    unsigned followMs;
} Profile;

/* Global timing (mirrors the .ino globals used by the stroke). */
static unsigned getReadyMs = 1000, holdMs = 600;
/* Rolling start (mirrors startMode / leadInMs / inLeadIn in tempo_trainer.ino): the comet approaches
 * from the target side as the backswing's first leg reflected through the ball, inside the countdown. */
static int startRolling = 0;
static unsigned minU(unsigned a, unsigned b) { return a < b ? a : b; }

/* ---- Easing (ported verbatim from tempo_trainer.ino:300-310) ---- */
static float easeInOut(float ph) { return 0.5f - 0.5f * cosf(ph * (float)M_PI); }
static float dropEase(float ph, float release01) {
    float pendular = 1.0f - cosf(ph * (float)M_PI / 2.0f);
    float lag      = ph * ph * ph * ph;
    return pendular + (lag - pendular) * release01;
}

/* ---- Putt: Grober's resonant pendulum (ported from the .ino; arXiv:0903.1762) ---- */
#define PI_F ((float)M_PI)
static const float GROBER_TOP = 2.0f * PI_F / 3.0f;
static const float GROBER_AMP = 1.2990381f;                          /* X(GROBER_TOP) = 3*sqrt(3)/4 */
#define GROBER_IMPACT_SLOPE ((2.0f * PI_F / 3.0f) / GROBER_AMP)
static float groberX(float th) { return sinf(th) - 0.5f * sinf(2.0f * th); }
static float puttBackEase(float ph) { return groberX(ph * GROBER_TOP) / GROBER_AMP; }
static float puttDownEase(float ph, float release01) {
    float pendular = 1.0f - groberX(GROBER_TOP + ph * (PI_F - GROBER_TOP)) / GROBER_AMP;
    float lag      = ph * ph * ph * ph;
    return pendular + (lag - pendular) * release01;
}

/* ---- Through-swing style (…0016): identical up to impact, differs only after it ---- */
enum { THROUGH_PENDULUM = 0, THROUGH_CONSTANT = 1, THROUGH_LONG = 2 };
static int throughMode = THROUGH_CONSTANT;
static const float LONG_FINISH_STRETCH = 1.5f;
/* Pendulum (and the long finish, its stretch): the downswing's last leg played backwards (pass its
 * ease at 1 - ph). Constant: a line. */
static float throughEase(float ph, float downEaseAtMirror) { return throughMode == THROUGH_CONSTANT ? ph : 1.0f - downEaseAtMirror; }
/* Long-finish stretch k (longFinishK in the .ino), putt only: time and length both scale by k, capped
 * so the finish CENTER - k * reach stays on the strip. 1 for every other style. */
static float longK_putt(Profile p) {
    if (throughMode != THROUGH_LONG || p.reachLeds == 0) return 1.0f;
    return fminf(LONG_FINISH_STRETCH, CENTER / (float)p.reachLeds);
}

/* Follow-through duration (see followDurMs in the .ino). `downSeg` is the segment that arrives at
 * impact: the whole downswing for a putt, the last leg (far end -> ball) for a full swing; `base`
 * is that segment's progress slope at impact; `k` the long-finish stretch (1 for a full swing).
 * followMs is only the on/off. */
static unsigned followDur(Profile p, unsigned downSeg, float base, float k) {
    if (p.followMs == 0) return 0;
    float r = p.release / 100.0f;
    if (throughMode != THROUGH_CONSTANT) { unsigned d = (unsigned)(downSeg * k); return d ? d : 1; }
    unsigned d = (unsigned)(downSeg / (base + (4.0f - base) * r));
    return d ? d : 1;
}
static unsigned fullDownLeg(Profile p) {
    float dOut = (NUM_LEDS - 1) - CENTER, dIn = (NUM_LEDS - 1) - (CENTER + (float)p.reachLeds);
    return p.downswingMs - (unsigned)(p.downswingMs * (dIn / (dIn + dOut)));
}
static unsigned followDur_putt(Profile p) { return followDur(p, p.downswingMs, GROBER_IMPACT_SLOPE, longK_putt(p)); }
static unsigned followDur_full(Profile p) { return followDur(p, fullDownLeg(p), PI_F / 2.0f, 1.0f); }

/* ---- The pure, stateless renderer kinematics (the Phase-1 core) ---- */
/* PUTT: center -> +amp (backswing) -> center (downswing, through impact) -> -k*amp (follow) -> hold. */
static float rollEase(float ph) { return ph + ph * ph - ph * ph * ph; }
static unsigned rollLeg_full(Profile p) {
    float dOut = (NUM_LEDS - 1) - CENTER, dIn = (NUM_LEDS - 1) - (CENTER + (float)p.reachLeds);
    return (unsigned)(p.backswingMs * (dOut / (dOut + dIn)));
}
static unsigned leadIn_putt(Profile p) { return startRolling ? minU(p.backswingMs, getReadyMs) : 0; }
static unsigned leadIn_full(Profile p) { return startRolling ? minU(rollLeg_full(p), getReadyMs) : 0; }
static float positionAt_putt(float u, Profile p) {
    if (u < getReadyMs && getReadyMs - u <= leadIn_putt(p))
        return CENTER - (float)p.reachLeds * ((getReadyMs - u) / (float)p.backswingMs);
    float amp = (float)p.reachLeds;
    if (u < getReadyMs) return CENTER;                                  u -= getReadyMs;
    if (u < p.backswingMs) { float ph = u / p.backswingMs; return CENTER + amp * (startRolling ? rollEase(ph) : puttBackEase(ph)); }
    u -= p.backswingMs;
    if (u < p.downswingMs) { float ph = u / p.downswingMs; return CENTER + amp * (1.0f - puttDownEase(ph, p.release / 100.0f)); }
    u -= p.downswingMs;
    unsigned fd = followDur_putt(p);
    float finish = amp * longK_putt(p);
    if (u < fd)            { float ph = u / fd;            return CENTER - finish * throughEase(ph, puttDownEase(1.0f - ph, p.release / 100.0f)); }
    return CENTER + (fd > 0 ? -finish : 0.0f);                          /* hold */
}

/* FULL: center -> red(end) -> amber(top) -> [pause] -> red -> center(impact) -> far end(0) -> hold.
 * Backswing/downswing time is split by distance exactly as runStrokeFull (tempo_trainer.ino:506-528). */
static float positionAt_full(float u, Profile p) {
    if (u < getReadyMs && getReadyMs - u <= leadIn_full(p))
        return CENTER - ((NUM_LEDS - 1) - CENTER) * ((getReadyMs - u) / (float)rollLeg_full(p));
    float amp       = (float)p.reachLeds;
    float center    = CENTER;
    float backRed   = NUM_LEDS - 1;
    float backAmber = CENTER + amp;
    float folRed    = 0.0f;
    float dOut = backRed - center;
    float dIn  = backRed - backAmber;
    unsigned bOut  = (unsigned)(p.backswingMs * (dOut / (dOut + dIn)));
    unsigned bIn   = p.backswingMs - bOut;
    unsigned dBack = (unsigned)(p.downswingMs * (dIn / (dIn + dOut)));
    unsigned dDown = p.downswingMs - dBack;

    if (u < getReadyMs) return center;                                  u -= getReadyMs;
    if (u < bOut)  { float ph = u / (float)bOut;  return center    + (backRed - center)    * (startRolling ? rollEase(ph) : easeInOut(ph)); } u -= bOut;
    if (u < bIn)   { float ph = u / (float)bIn;   return backRed   + (backAmber - backRed) * easeInOut(ph); } u -= bIn;
    if (u < p.topHoldMs) return backAmber;                              u -= p.topHoldMs;
    if (u < dBack) { float ph = u / (float)dBack; return backAmber + (backRed - backAmber) * easeInOut(ph); } u -= dBack;
    if (u < dDown) { float ph = u / (float)dDown; return backRed   + (center - backRed)    * dropEase(ph, p.release / 100.0f); } u -= dDown;
    unsigned fd = followDur_full(p);
    if (u < fd) { float ph = u / (float)fd; return center + (folRed - center) * throughEase(ph, dropEase(1.0f - ph, p.release / 100.0f)); } u -= fd;
    return (fd > 0 ? folRed : center);                                  /* hold */
}

static unsigned cycleDuration_putt(Profile p) { return getReadyMs + p.backswingMs + p.downswingMs + followDur_putt(p) + holdMs; }
static unsigned cycleDuration_full(Profile p) { return getReadyMs + p.backswingMs + p.topHoldMs + p.downswingMs + followDur_full(p) + holdMs; }

/* The follow-through must leave impact at the speed the downswing arrived with, and hold it:
 * compare LEDs/ms just before impact, just after, and just before the finish. */
static void checkFollowSpeed(const char* mode, float (*f)(float, Profile), Profile p, float tImpact, unsigned fd);

/* ---- Test harness ---- */
static int failures = 0;
static void check(const char* name, float got, float want, float eps) {
    if (fabsf(got - want) > eps) { printf("  FAIL %-34s got %.4f want %.4f\n", name, got, want); failures++; }
    else                         { printf("  ok   %-34s %.4f\n", name, got); }
}

/* Continuity: sample densely and assert no step larger than the fastest legit per-ms move. */
static void checkContinuity(const char* mode, float (*f)(float, Profile), Profile p, unsigned dur) {
    float prev = f(0, p), maxStep = 0;
    for (unsigned u = 1; u < dur; u++) { float cur = f((float)u, p); float d = fabsf(cur - prev); if (d > maxStep) maxStep = d; prev = cur; }
    /* Peak speed ~ amp over the shortest active segment; 3 LEDs/ms is a generous continuity ceiling. */
    if (maxStep > 3.0f) { printf("  FAIL %-8s continuity: max per-ms step %.3f LEDs\n", mode, maxStep); failures++; }
    else                 printf("  ok   %-8s continuity: max per-ms step %.3f LEDs\n", mode, maxStep);
}

static void checkFollowSpeed(const char* mode, float (*f)(float, Profile), Profile p, float tImpact, unsigned fd) {
    const float h = 0.5f;
    float vIn   = (f(tImpact - 0.01f, p) - f(tImpact - 0.01f - h, p)) / h;
    float vOut  = (f(tImpact + h, p) - f(tImpact, p)) / h;
    float vLate = (f(tImpact + fd - 0.01f, p) - f(tImpact + fd - 0.01f - h, p)) / h;
    char name[64];
    /* 3%: the duration is truncated to whole ms, and vIn is a finite difference on a curve. */
    snprintf(name, sizeof name, "%s speed kept through impact", mode); check(name, vOut,  vIn,  fabsf(vIn) * 0.03f);
    if (throughMode == THROUGH_CONSTANT) {
        snprintf(name, sizeof name, "%s no slowing to the finish", mode);  check(name, vLate, vOut, fabsf(vOut) * 0.001f);
    } else {
        snprintf(name, sizeof name, "%s comes to rest at the finish", mode); check(name, vLate, 0.0f, fabsf(vOut) * 0.02f);
    }
}

/* Grober's three signatures, checked on the default putt. */
static void checkGrober(Profile p) {
    const float t0 = getReadyMs, top = t0 + p.backswingMs, impact = top + p.downswingMs, h = 0.5f;
    check("takeaway starts from rest",   (positionAt_putt(t0 + h, p) - positionAt_putt(t0, p)) / h, 0.0f, 0.001f);
    check("rest at the top",             (positionAt_putt(top + h, p) - positionAt_putt(top - h, p)) / (2 * h), 0.0f, 0.001f);
    /* halfway through the backswing TIME the putter is only a third of the way back */
    check("half-time backswing = 1/3",   (positionAt_putt(t0 + p.backswingMs / 2.0f, p) - CENTER) / p.reachLeds, 0.3333f, 0.002f);
    /* impact speed is 1.61x the downswing's average speed */
    float vImpact = (positionAt_putt(impact - 0.01f, p) - positionAt_putt(impact - 0.01f - h, p)) / h;
    float vAvg    = -(float)p.reachLeds / p.downswingMs;
    check("impact / average speed 1.61", vImpact / vAvg, 1.6123f, 0.01f);
    /* zero acceleration at impact: speed is flat over the last few ms */
    float vJustBefore = (positionAt_putt(impact - 5.0f, p) - positionAt_putt(impact - 5.0f - h, p)) / h;
    check("constant speed into impact",  vJustBefore / vImpact, 1.0f, 0.002f);
}

int main(void) {
    Profile putt = { 650, 325, 23, 0,   0,  350 };   /* the .ino PUTT default (a 5 ft putt) */
    Profile full = { 800, 267, 60, 0,   55, 300 };   /* the .ino FULL default (Tour Tempo 24/8, no top pause) */

    printf("PUTT waypoints (amp=%d):\n", putt.reachLeds);
    check("start = center",        positionAt_putt(0, putt),                                        CENTER, 0.01f);
    check("top of backswing",      positionAt_putt(getReadyMs + putt.backswingMs - 0.001f, putt),   CENTER + putt.reachLeds, 0.05f);
    check("impact (end downswing)",positionAt_putt(getReadyMs + putt.backswingMs + putt.downswingMs - 0.001f, putt), CENTER, 0.05f);
    check("follow end = -amp",     positionAt_putt(getReadyMs + putt.backswingMs + putt.downswingMs + followDur_putt(putt) - 0.001f, putt), CENTER - putt.reachLeds, 0.05f);
    checkFollowSpeed("PUTT", positionAt_putt, putt, getReadyMs + putt.backswingMs + putt.downswingMs, followDur_putt(putt));
    checkGrober(putt);
    check("constant through = 201 ms", (float)followDur_putt(putt), 201.0f, 0.5f);
    { Profile lag = putt; lag.release = 60;
      checkFollowSpeed("PUTT lag60", positionAt_putt, lag, getReadyMs + lag.backswingMs + lag.downswingMs, followDur_putt(lag)); }
    { Profile off = putt; off.followMs = 0;
      check("follow off = stays at ball", positionAt_putt(getReadyMs + off.backswingMs + off.downswingMs + 50, off), CENTER, 0.01f); }
    checkContinuity("PUTT", positionAt_putt, putt, cycleDuration_putt(putt));

    printf("FULL waypoints (amp=%d):\n", full.reachLeds);
    float amp = full.reachLeds;
    unsigned bOut = (unsigned)(full.backswingMs * ((NUM_LEDS-1-CENTER) / ((NUM_LEDS-1-CENTER) + (NUM_LEDS-1-(CENTER+amp)))));
    check("start = center",        positionAt_full(0, full),                                        CENTER, 0.01f);
    check("end bOut = red end",    positionAt_full(getReadyMs + bOut - 0.001f, full),               NUM_LEDS - 1, 0.5f);
    check("top of backswing=amber",positionAt_full(getReadyMs + full.backswingMs - 0.001f, full),   CENTER + amp, 0.5f);
    check("impact = center",       positionAt_full(getReadyMs + full.backswingMs + full.topHoldMs + full.downswingMs - 0.001f, full), CENTER, 0.5f);
    check("follow end = far(0)",   positionAt_full(getReadyMs + full.backswingMs + full.topHoldMs + full.downswingMs + followDur_full(full) - 0.001f, full), 0.0f, 0.5f);
    checkFollowSpeed("FULL", positionAt_full, full, getReadyMs + full.backswingMs + full.topHoldMs + full.downswingMs, followDur_full(full));
    checkContinuity("FULL", positionAt_full, full, cycleDuration_full(full));
    { Profile held = full; held.topHoldMs = 150;      /* the default has no pause; keep the pause path covered */
      const float top = getReadyMs + held.backswingMs;
      check("top pause: still at amber mid-pause", positionAt_full(top + held.topHoldMs / 2.0f, held), CENTER + amp, 0.5f);
      check("top pause: impact = center", positionAt_full(top + held.topHoldMs + held.downswingMs - 0.001f, held), CENTER, 0.5f);
      checkContinuity("FULL pause150", positionAt_full, held, cycleDuration_full(held)); }

    /* Pendulum through-swing: same stroke up to impact, same finish, decelerating to rest. */
    printf("PENDULUM through-swing:\n");
    { float before[4]; const float ts[4] = { 1100, 1400, 1700, 1974 };
      for (int i = 0; i < 4; i++) before[i] = positionAt_putt(ts[i], putt);
      throughMode = THROUGH_PENDULUM;
      for (int i = 0; i < 4; i++) check("identical before impact", positionAt_putt(ts[i], putt), before[i], 0.0f);
      check("pendulum through = the downswing time", (float)followDur_putt(putt), (float)putt.downswingMs, 0.0f);
      check("pendulum through (full) = the downswing's last leg", (float)followDur_full(full), (float)fullDownLeg(full), 0.0f);
      { const float imp = getReadyMs + putt.backswingMs + putt.downswingMs;      /* mirrored through the ball */
        for (float d = 20; d < putt.downswingMs; d += 75)
          check("pendulum through mirrors the downswing", positionAt_putt(imp + d, putt), 2.0f * CENTER - positionAt_putt(imp - d, putt), 0.02f); }
      check("follow end = -amp", positionAt_putt(getReadyMs + putt.backswingMs + putt.downswingMs + followDur_putt(putt) - 0.001f, putt), CENTER - putt.reachLeds, 0.05f);
      checkFollowSpeed("PUTT", positionAt_putt, putt, getReadyMs + putt.backswingMs + putt.downswingMs, followDur_putt(putt));
      checkFollowSpeed("FULL", positionAt_full, full, getReadyMs + full.backswingMs + full.topHoldMs + full.downswingMs, followDur_full(full));
      checkContinuity("PUTT", positionAt_putt, putt, cycleDuration_putt(putt));
      checkContinuity("FULL", positionAt_full, full, cycleDuration_full(full));
      throughMode = THROUGH_CONSTANT; }

    /* Long finish (1.5x): the pendulum finish stretched by k in time and length alike, so it still
     * leaves the ball at impact speed; k shrinks so the finish stays on the strip. Full swing: = pendulum. */
    printf("LONG finish:\n");
    { const float imp = getReadyMs + putt.backswingMs + putt.downswingMs;
      float before[4]; const float ts[4] = { 1100, 1400, 1700, 1974 };
      for (int i = 0; i < 4; i++) before[i] = positionAt_putt(ts[i], putt);
      throughMode = THROUGH_PENDULUM;
      unsigned pendFd = followDur_putt(putt);
      float pend[8]; for (int i = 0; i < 8; i++) pend[i] = positionAt_putt(imp + i * 40.0f, putt);
      throughMode = THROUGH_LONG;
      for (int i = 0; i < 4; i++) check("identical before impact", positionAt_putt(ts[i], putt), before[i], 0.0f);
      check("k = 1.5 at reach 23", longK_putt(putt), 1.5f, 0.0f);
      check("long through = 1.5 x the downswing", (float)followDur_putt(putt), (float)(unsigned)(putt.downswingMs * 1.5f), 0.0f);
      check("long through = 1.5 x pendulum (ms)", (float)followDur_putt(putt), 1.5f * pendFd, 1.0f);
      { unsigned fd = followDur_putt(putt);
        check("finish = CENTER - 1.5 amp", positionAt_putt(imp + fd - 0.001f, putt), CENTER - 1.5f * putt.reachLeds, 0.05f);
        check("hold at CENTER - 1.5 amp", positionAt_putt(imp + fd + 100.0f, putt), CENTER - 1.5f * putt.reachLeds, 0.0f);
        checkFollowSpeed("PUTT long", positionAt_putt, putt, imp, fd); }
      for (int i = 1; i < 8; i++)                     /* the pendulum through-swing, scaled by k on both axes */
        check("long = pendulum stretched 1.5x", positionAt_putt(imp + i * 40.0f * 1.5f, putt) - CENTER, 1.5f * (pend[i] - CENTER), 0.05f);
      { Profile lag = putt; lag.release = 60;
        checkFollowSpeed("PUTT long lag60", positionAt_putt, lag, imp, followDur_putt(lag)); }
      checkContinuity("PUTT long", positionAt_putt, putt, cycleDuration_putt(putt));
      check("cycle uses the long through", (float)cycleDuration_putt(putt),
            (float)(getReadyMs + putt.backswingMs + putt.downswingMs + followDur_putt(putt) + holdMs), 0.0f);
      { Profile off = putt; off.followMs = 0;
        check("follow off = no through", (float)followDur_putt(off), 0.0f, 0.0f);
        check("follow off = stays at ball", positionAt_putt(imp + 50, off), CENTER, 0.0f); }
      /* A long reach: 1.5 x 60 would run off the strip, so k shrinks to land the finish on LED 0. */
      { Profile wide = putt; wide.reachLeds = 60;
        const float kw = CENTER / 60.0f;                                  /* 71.5 / 60 = 1.1917 */
        unsigned fd = followDur_putt(wide);
        check("k capped at amp 60 = 71.5/60", longK_putt(wide), kw, 0.0f);
        check("capped through = k x the downswing", (float)fd, (float)(unsigned)(wide.downswingMs * kw), 0.0f);
        check("capped finish = LED 0", positionAt_putt(imp + fd + 100.0f, wide), 0.0f, 0.001f);
        check("capped finish = CENTER - k amp", positionAt_putt(imp + fd - 0.001f, wide), CENTER - kw * 60.0f, 0.05f);
        checkFollowSpeed("PUTT long amp60", positionAt_putt, wide, imp, fd);
        checkContinuity("PUTT long amp60", positionAt_putt, wide, cycleDuration_putt(wide)); }
      { Profile edge = putt; edge.reachLeds = 47;                      /* 1.5 x 47 = 70.5: still uncapped */
        check("k uncapped at amp 47", longK_putt(edge), 1.5f, 0.0f);
        edge.reachLeds = HALF;                                         /* the widest reach the stick allows */
        check("finish on the strip at amp HALF", positionAt_putt(imp + followDur_putt(edge) + 1.0f, edge) >= 0.0f ? 1.0f : 0.0f, 1.0f, 0.0f); }
      /* Full swing: the finish is already the strip end, so the long finish is exactly the pendulum. */
      { unsigned fdLong = followDur_full(full); unsigned cdLong = cycleDuration_full(full);
        float maxDiff = 0;
        for (unsigned u = 0; u < cdLong; u++) { float a = positionAt_full((float)u, full);
          throughMode = THROUGH_PENDULUM; float b = positionAt_full((float)u, full); throughMode = THROUGH_LONG;
          if (fabsf(a - b) > maxDiff) maxDiff = fabsf(a - b); }
        throughMode = THROUGH_PENDULUM;
        check("full: long through = pendulum (ms)", (float)fdLong, (float)followDur_full(full), 0.0f);
        check("full: long cycle = pendulum", (float)cdLong, (float)cycleDuration_full(full), 0.0f);
        check("full: long positions = pendulum", maxDiff, 0.0f, 0.0f); }
      throughMode = THROUGH_CONSTANT; }

    /* Rolling start: the comet comes in from the target side at a steady speed and rolls through the
     * ball into the backswing with no pause; the top, the downswing and the cycle length are untouched. */
    printf("ROLLING start:\n");
    { const float g = (float)getReadyMs, h = 0.5f;
      const float top = g + putt.backswingMs;
      float ref[4]; const float ts[4] = { top, top + 100, top + 250, top + 500 };   /* top, downswing, follow */
      for (int i = 0; i < 4; i++) ref[i] = positionAt_putt(ts[i], putt);
      unsigned cd = cycleDuration_putt(putt);
      startRolling = 1;
      for (int i = 0; i < 4; i++) check("top and downswing unchanged", positionAt_putt(ts[i], putt), ref[i], 0.0f);
      check("cycle length unchanged", (float)cycleDuration_putt(putt), (float)cd, 0.0f);
      check("putt: appears at -amp", positionAt_putt(g - leadIn_putt(putt), putt), CENTER - putt.reachLeds, 0.1f);
      check("putt: at the ball as the backswing starts", positionAt_putt(g - 0.001f, putt), CENTER, 0.05f);
      check("putt: before the lead-in it waits at the ball", positionAt_putt(g - leadIn_putt(putt) - 1.0f, putt), CENTER, 0.0f);
      check("putt: the approach lasts one backswing", (float)leadIn_putt(putt), (float)putt.backswingMs, 0.0f);
      { const float v0 = (float)putt.reachLeds / putt.backswingMs;                /* LEDs per ms */
        for (float d = 2; d <= 400; d += 99) {                       /* steady all the way in */
          float vin = (positionAt_putt(g - d + h, putt) - positionAt_putt(g - d - h, putt)) / (2 * h);
          check("putt: steady approach speed", vin, v0, 0.002f);
        }
        float vout = (positionAt_putt(g + 1 + h, putt) - positionAt_putt(g + 1 - h, putt)) / (2 * h);
        check("putt: no pause at the ball (same speed leaving it)", vout, v0, 0.002f); }
      check("putt: backswing still ends at the top", positionAt_putt(top - 0.001f, putt), CENTER + putt.reachLeds, 0.05f);
      check("full: appears at the far end", positionAt_full(g - leadIn_full(full), full), 0.0f, 0.5f);
      check("full: at the ball as the backswing starts", positionAt_full(g - 0.001f, full), CENTER, 0.05f);
      { float vin  = (positionAt_full(g - 2 + h, full) - positionAt_full(g - 2 - h, full)) / (2 * h);
        float vout = (positionAt_full(g + 2 + h, full) - positionAt_full(g + 2 - h, full)) / (2 * h);
        check("full: no pause at the ball", vout, vin, 0.005f);
        check("full: moving at the ball", vin > 0.05f ? 1.0f : 0.0f, 1.0f, 0.0f); }
      { float maxStep = 0;                                           /* from its appearance on, no jump */
        for (float u = g - leadIn_putt(putt); u < cycleDuration_putt(putt); u += 1.0f) {
          float st = fabsf(positionAt_putt(u + 1.0f, putt) - positionAt_putt(u, putt)); if (st > maxStep) maxStep = st; }
        check("putt: continuous from appearance to finish", maxStep > 3.0f ? maxStep : 0.0f, 0.0f, 0.0f); }
      { unsigned keep = getReadyMs; getReadyMs = 300;                /* countdown shorter than the approach */
        check("short countdown: lead-in is clipped to it", (float)leadIn_putt(putt), 300.0f, 0.0f);
        check("short countdown: still meets the ball", positionAt_putt(299.999f, putt), CENTER, 0.05f);
        getReadyMs = keep; }
      startRolling = 0; }

    /* Statelessness: same u twice ⇒ identical (no history). */
    check("stateless putt repeat", positionAt_putt(1234, putt), positionAt_putt(1234, putt), 0.0f);
    check("stateless full repeat", positionAt_full(1234, full), positionAt_full(1234, full), 0.0f);

    printf("\n%s (%d failure%s)\n", failures ? "GOLDEN PARITY FAILED" : "GOLDEN PARITY PASSED",
           failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
