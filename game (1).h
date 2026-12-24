// Pocket Drift - game logic and software renderer (no hardware code in here)
#pragma once
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

#define SCR_W 320
#define SCR_H 170

// ---- tune these ----
#define STEER_PER_TICK 0.11f   // radians per encoder step
// top speed, acceleration and grip are per car: see CARS below
#define HANDBRAKE_GRIP 1.0f
#define LAPS           3

#define WORLD_W 1024
#define WORLD_H 768
#define CELL 4
#define MAP_W (WORLD_W / CELL)
#define MAP_H (WORLD_H / CELL)
#define ROAD_R 40
#define NSEG 40
#define NTRK 4
#define FREE_TRACK 3   // the concrete lot
#define NCONE 200
#define NCAR 10
#define NSKID 500
#define NSMOKE 40

static inline uint16_t RGB(int r, int g, int b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}

struct Track { const char *name; int n; int16_t p[12][2]; };
static const Track TRACKS[NTRK] = {
  {"SUNSET OVAL", 8, {{250,150},{520,130},{800,170},{900,380},{780,600},{500,620},{220,590},{120,370}}},
  {"KIDNEY RUN", 10, {{200,140},{480,120},{820,140},{910,320},{780,450},{880,630},{640,670},{460,480},{200,620},{110,370}}},
  {"SNAKE PASS", 12, {{150,120},{360,110},{470,290},{620,130},{870,120},{900,340},{720,410},{900,620},{620,660},{420,500},{200,650},{110,400}}},
  {"CONCRETE LOT", 10, {{220,160},{500,150},{800,150},{890,300},{700,370},{880,520},{790,640},{500,600},{220,630},{150,390}}},
};

// hl/hw = half length/width in pixels; top, accel, grip set how each one drives
struct Car { const char *name; float hl, hw, top, accel, grip; uint16_t body, trim; bool wing, stripe, popups; };
static const Car CARS[NCAR] = {
  {"PORSCHE 911",        10.0f, 6.0f, 172, 140, 3.4f, RGB(220,30,30),   RGB(120,10,10),   true,  false, false},
  {"CORVETTE C5",        11.0f, 6.5f, 180, 145, 3.0f, RGB(255,200,0),   RGB(30,30,30),    false, true,  false},
  {"TOYOTA SUPRA MK4",   11.0f, 6.5f, 176, 140, 3.2f, RGB(255,120,0),   RGB(255,255,255), true,  false, false},
  {"NISSAN SKYLINE R34", 11.0f, 6.0f, 174, 138, 3.8f, RGB(30,90,220),   RGB(200,210,230), true,  false, false},
  {"NISSAN SILVIA S15",  10.0f, 5.5f, 165, 132, 2.8f, RGB(190,195,205), RGB(150,60,200),  true,  false, false},
  {"MAZDA RX-7",         10.0f, 6.0f, 170, 138, 2.9f, RGB(200,0,60),    RGB(40,0,10),     true,  false, true},
  {"TOYOTA AE86",         9.0f, 5.0f, 150, 125, 2.5f, RGB(240,240,240), RGB(20,20,20),    false, false, true},
  {"BMW E36",            10.5f, 5.5f, 162, 130, 3.1f, RGB(40,40,50),    RGB(0,170,255),   false, true,  false},
  {"MAZDA MIATA",         8.5f, 5.0f, 148, 135, 3.0f, RGB(30,170,90),   RGB(240,240,240), false, true,  true},
  {"HONDA CIVIC EG",      9.0f, 5.5f, 155, 135, 3.6f, RGB(130,40,200),  RGB(120,255,60),  true,  false, false},
};
struct Cone { float x, y, vx, vy; bool hit; };

enum State { TITLE, CARSEL, COUNTDOWN, RACE, PAUSED, DONE };
struct Input { int ticks; bool knobPressed; bool knobHeld; bool sidePressed; };

struct Game {
  uint16_t *fb = nullptr;
  uint8_t map[MAP_W * MAP_H];
  float path[12 * NSEG][2];
  int npath = 0, track = 0, car = 0, roadR = ROAD_R;
  Cone cones[NCONE]; int ncone = 0, conesHit = 0;
  State state = TITLE;
  float x, y, vx, vy, heading, target, timer, raceTime;
  int progress, lap;
  float score, pending, mult, driftTime, idleTime, msgTime;
  int best[NTRK] = {0, 0, 0, 0};
  bool newBest = false, offroad = false, drifting = false, handbrake = false;
  const char *msg = "";
  char msgBuf[24];
  int16_t skid[NSKID][2]; int skidHead = 0, skidCount = 0;
  struct { float x, y, life; } smoke[NSMOKE]; int smokeHead = 0;
  float camx, camy;

  // ---------- setup ----------
  void load(int t) {
    track = t;
    const Track &tr = TRACKS[t];
    npath = 0;
    for (int i = 0; i < tr.n; i++) {
      const int16_t *a = tr.p[(i + tr.n - 1) % tr.n], *b = tr.p[i],
                    *c = tr.p[(i + 1) % tr.n], *d = tr.p[(i + 2) % tr.n];
      for (int s = 0; s < NSEG; s++) {
        float u = (float)s / NSEG, u2 = u * u, u3 = u2 * u;
        for (int k = 0; k < 2; k++)
          path[npath][k] = 0.5f * (2 * b[k] + (c[k] - a[k]) * u +
              (2 * a[k] - 5 * b[k] + 4 * c[k] - d[k]) * u2 +
              (3 * b[k] - a[k] - 3 * c[k] + d[k]) * u3);
        npath++;
      }
    }
    // cell values: 0 grass, 1 road, 2 kerb
    memset(map, 0, sizeof(map));
    roadR = freeMode() ? 48 : ROAD_R;
    if (!freeMode()) stamp(roadR + 6, 2);
    stamp(roadR, 1);
    resetCar();
  }

  void stamp(int r, uint8_t v) {
    for (int i = 0; i < npath; i += 2) {
      int cx = (int)path[i][0] / CELL, cy = (int)path[i][1] / CELL, cr = r / CELL;
      for (int j = -cr; j <= cr; j++)
        for (int k = -cr; k <= cr; k++) {
          int mx = cx + k, my = cy + j;
          if (j * j + k * k <= cr * cr && mx >= 0 && my >= 0 && mx < MAP_W && my < MAP_H)
            map[my * MAP_W + mx] = v;
        }
    }
  }

  bool freeMode() const { return track == FREE_TRACK; }

  // stand a row of cones along both edges of the lot's racing line
  void placeCones() {
    ncone = conesHit = 0;
    if (!freeMode()) return;
    float run = 0;
    for (int i = 0; i < npath; i++) {
      int j = (i + 1) % npath;
      float dx = path[j][0] - path[i][0], dy = path[j][1] - path[i][1], l = sqrtf(dx * dx + dy * dy);
      run += l;
      if (run < 46 || l <= 0) continue;
      run = 0;
      for (int side = -1; side <= 1; side += 2) {
        float cx = path[i][0] - dy / l * roadR * side, cy = path[i][1] + dx / l * roadR * side;
        bool blocks = false;   // never drop a cone in the middle of the lane
        for (int k = 0; k < npath; k += 2) {
          float ex = path[k][0] - cx, ey = path[k][1] - cy;
          if (ex * ex + ey * ey < (roadR - 6) * (roadR - 6)) { blocks = true; break; }
        }
        if (!blocks && ncone < NCONE) cones[ncone++] = {cx, cy, 0, 0, false};
      }
    }
  }

  void moveCones(float dt) {
    float fx = cosf(heading), fy = sinf(heading), hl = CARS[car].hl, hw = CARS[car].hw;
    float speed = sqrtf(vx * vx + vy * vy);
    for (int i = 0; i < ncone; i++) {
      Cone &c = cones[i];
      float dx = c.x - x, dy = c.y - y;
      float u = dx * fx + dy * fy, v = -dx * fy + dy * fx;
      if (fabsf(u) < hl + 3 && fabsf(v) < hw + 3) {
        float d = sqrtf(dx * dx + dy * dy) + 0.1f;
        c.vx = vx * 1.15f + dx / d * (40 + speed * 0.3f);
        c.vy = vy * 1.15f + dy / d * (40 + speed * 0.3f);
        if (!c.hit) { c.hit = true; conesHit++; }
      }
      c.x += c.vx * dt; c.y += c.vy * dt;
      float drag = expf(-3 * dt);
      c.vx *= drag; c.vy *= drag;
      if (c.x < 4 || c.x > WORLD_W - 4) { c.vx = -c.vx; c.x = c.x < 4 ? 4 : WORLD_W - 4; }
      if (c.y < 4 || c.y > WORLD_H - 4) { c.vy = -c.vy; c.y = c.y < 4 ? 4 : WORLD_H - 4; }
    }
  }

  void resetCar() {
    x = path[0][0]; y = path[0][1];
    heading = target = atan2f(path[4][1] - y, path[4][0] - x);
    vx = vy = 0; progress = 0; lap = 0; raceTime = 0;
    score = pending = 0; mult = 1; driftTime = idleTime = msgTime = 0;
    skidHead = skidCount = 0; memset(smoke, 0, sizeof(smoke));
    newBest = offroad = drifting = handbrake = false;
    camx = x; camy = y;
    placeCones();
  }

  void say(const char *m) { msg = m; msgTime = 1.4f; }

  // ---------- update ----------
  void update(const Input &in, float dt) {
    switch (state) {
      case TITLE:
        if (in.ticks) load((track + (in.ticks > 0 ? 1 : NTRK - 1)) % NTRK);
        if (in.knobPressed) state = CARSEL;
        break;
      case CARSEL:
        if (in.ticks) car = (car + (in.ticks > 0 ? 1 : NCAR - 1)) % NCAR;
        if (in.knobPressed) { resetCar(); state = COUNTDOWN; timer = 3; }
        if (in.sidePressed) state = TITLE;
        break;
      case COUNTDOWN:
        timer -= dt;
        if (timer <= 0) { state = RACE; say("GO!"); }
        break;
      case RACE:
        if (in.sidePressed) { state = PAUSED; break; }
        drive(in, dt);
        break;
      case PAUSED:
        if (in.knobPressed) state = RACE;
        if (in.sidePressed) {
          if (freeMode()) { bank(); record(); }   // free mode saves when you leave
          resetCar(); state = TITLE;
        }
        break;
      case DONE:
        timer += dt;
        if (timer > 1 && (in.knobPressed || in.sidePressed)) { resetCar(); state = TITLE; }
        break;
    }
  }

  void bank() {
    if (pending >= 1) {
      score += pending;
      snprintf(msgBuf, sizeof(msgBuf), "+%d", (int)pending);
      say(msgBuf);
    }
    pending = 0; mult = 1; driftTime = 0;
  }

  void drive(const Input &in, float dt) {
    raceTime += dt;
    if (msgTime > 0) msgTime -= dt;

    target += in.ticks * STEER_PER_TICK;
    float d = target - heading;
    if (d > 1.6f) { target = heading + 1.6f; d = 1.6f; }
    if (d < -1.6f) { target = heading - 1.6f; d = -1.6f; }
    float turn = d * (1 - expf(-9 * dt));
    float maxTurn = 4.5f * dt;
    if (turn > maxTurn) turn = maxTurn;
    if (turn < -maxTurn) turn = -maxTurn;
    heading += turn;

    handbrake = in.knobHeld;
    float fx = cosf(heading), fy = sinf(heading);
    float fwd = vx * fx + vy * fy, lat = -vx * fy + vy * fx;
    const Car &cr = CARS[car];
    float top = offroad ? 70 : (handbrake ? cr.top * 0.72f : cr.top);
    if (fwd < top) fwd += cr.accel * dt;
    else fwd -= (fwd - top) * 2.5f * dt;
    float kept = lat * expf(-(handbrake ? HANDBRAKE_GRIP : cr.grip) * dt);
    if (fwd > 0 && fwd < top) fwd += (fabsf(lat) - fabsf(kept)) * 0.5f;  // carry speed out of slides
    lat = kept;
    vx = fx * fwd - fy * lat;
    vy = fy * fwd + fx * lat;
    x += vx * dt; y += vy * dt;
    if (x < 8) { x = 8; vx = 0; }
    if (y < 8) { y = 8; vy = 0; }
    if (x > WORLD_W - 8) { x = WORLD_W - 8; vx = 0; }
    if (y > WORLD_H - 8) { y = WORLD_H - 8; vy = 0; }

    offroad = !freeMode() && map[(int)y / CELL * MAP_W + (int)x / CELL] == 0;
    float speed = sqrtf(vx * vx + vy * vy);
    float angle = atan2f(fabsf(lat), fabsf(fwd));
    drifting = !offroad && speed > 60 && angle > 0.22f;

    if (drifting) {
      idleTime = 0; driftTime += dt;
      mult = 1 + (int)(driftTime / 1.2f);
      if (mult > 5) mult = 5;
      pending += speed * angle * mult * dt * 0.8f;
      float side = 5;
      for (int s = -1; s <= 1; s += 2) {
        skid[skidHead][0] = x - fx * 6 - fy * side * s;
        skid[skidHead][1] = y - fy * 6 + fx * side * s;
        skidHead = (skidHead + 1) % NSKID;
        if (skidCount < NSKID) skidCount++;
      }
      smoke[smokeHead] = {x - fx * 8, y - fy * 8, 0.5f};
      smokeHead = (smokeHead + 1) % NSMOKE;
    } else {
      idleTime += dt;
      if (idleTime > 0.7f) bank();
    }
    if (offroad && pending >= 1) { pending = 0; mult = 1; driftTime = 0; say("LOST IT!"); }
    for (auto &s : smoke) if (s.life > 0) s.life -= dt;

    moveCones(dt);

    // lap progress: only search near where we already are, so no shortcuts
    int bestI = progress; float bestD = 1e12f;
    for (int k = -30; k <= 30; k++) {
      int i = (progress + k + npath) % npath;
      float dx = path[i][0] - x, dy = path[i][1] - y, dd = dx * dx + dy * dy;
      if (dd < bestD) { bestD = dd; bestI = i; }
    }
    if (bestD < (roadR + 30) * (roadR + 30)) {
      if (progress > npath - 60 && bestI < 60) {
        lap++;
        if (freeMode()) say("LAP DONE");
        else if (lap >= LAPS) finish();
        else say(lap == LAPS - 1 ? "FINAL LAP" : "LAP 2");
        progress = bestI;
      } else if (!(progress < 60 && bestI > npath - 60)) progress = bestI;
    }
  }

  void finish() {
    bank(); msgTime = 0;
    state = DONE; timer = 0;
    record();
  }

  void record() {
    if ((int)score > best[track]) { best[track] = score; newBest = true; }
  }

  // ---------- drawing ----------
  void px(int X, int Y, uint16_t c) {
    if (X >= 0 && Y >= 0 && X < SCR_W && Y < SCR_H) fb[Y * SCR_W + X] = c;
  }
  void rect(int X, int Y, int w, int h, uint16_t c) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) px(X + i, Y + j, c);
  }
  void shade(int X, int Y, int w, int h) {
    for (int j = Y; j < Y + h; j++)
      for (int i = X; i < X + w; i++)
        if (i >= 0 && j >= 0 && i < SCR_W && j < SCR_H)
          fb[j * SCR_W + i] = (fb[j * SCR_W + i] >> 1) & 0x7BEF;
  }

  // 3x5 font, one octal digit per row
  static uint16_t glyph(char c) {
    static const uint16_t num[10] = {075557,026227,071747,071717,055711,074717,074757,071111,075757,075717};
    static const uint16_t abc[26] = {025755,065656,034443,065556,074647,074644,034553,055755,072227,011152,
      055655,044447,057755,065555,025552,065644,025573,065655,034216,072222,055557,055552,055775,055255,055222,071247};
    if (c >= '0' && c <= '9') return num[c - '0'];
    if (c >= 'A' && c <= 'Z') return abc[c - 'A'];
    switch (c) {
      case '!': return 022202; case '+': return 002720; case '-': return 000700;
      case ':': return 002020; case '/': return 011244; case '.': return 000002;
      case '<': return 012421; case '>': return 042124;
    }
    return 0;
  }
  void text(int X, int Y, const char *s, int sc, uint16_t c) {
    for (; *s; s++, X += 4 * sc) {
      uint16_t g = glyph(*s);
      for (int r = 0; r < 5; r++)
        for (int k = 0; k < 3; k++)
          if (g & (1 << ((4 - r) * 3 + 2 - k))) {
            rect(X + k * sc + 1, Y + r * sc + 1, sc, sc, 0);
            rect(X + k * sc, Y + r * sc, sc, sc, c);
          }
    }
  }
  void ctext(int Y, const char *s, int sc, uint16_t c) {
    text((SCR_W - ((int)strlen(s) * 4 - 1) * sc) / 2, Y, s, sc, c);
  }

  void drawWorld() {
    int ox = (int)camx - SCR_W / 2, oy = (int)camy - SCR_H / 2;
    for (int sy = 0; sy < SCR_H; sy++) {
      int wy = oy + sy;
      uint16_t *row = fb + sy * SCR_W;
      for (int sx = 0; sx < SCR_W; sx++) {
        int wx = ox + sx;
        uint8_t v = 0;
        if (wx >= 0 && wy >= 0 && wx < WORLD_W && wy < WORLD_H) v = map[wy / CELL * MAP_W + wx / CELL];
        if (freeMode()) {
          if (wx < 0 || wy < 0 || wx >= WORLD_W || wy >= WORLD_H) row[sx] = RGB(60, 55, 50);
          else if ((wx & 63) == 0 || (wy & 63) == 0) row[sx] = RGB(105, 103, 98);      // slab seams
          else if (v == 1) row[sx] = RGB(128, 126, 120);
          else row[sx] = ((wx * 7 + wy * 13) % 31 == 0) ? RGB(140, 138, 132) : RGB(155, 152, 145);
        }
        else if (v == 1) row[sx] = RGB(66, 66, 76);
        else if (v == 2) row[sx] = (((wx + wy) >> 4) & 1) ? RGB(220, 50, 50) : RGB(235, 235, 235);
        else row[sx] = (((wx >> 5) ^ (wy >> 5)) & 1) ? RGB(44, 128, 62) : RGB(38, 114, 55);
      }
    }
    // start line, drawn across the road
    float tx = path[1][0] - path[0][0], ty = path[1][1] - path[0][1], l = sqrtf(tx * tx + ty * ty);
    tx /= l; ty /= l;
    for (int a = -roadR + 2; a < roadR - 2; a++)
      for (int b = 0; b < 8; b++)
        px((int)(path[0][0] - ty * a + tx * b) - ox, (int)(path[0][1] + tx * a + ty * b) - oy,
           (((a + 64) / 4 + b / 4) & 1) ? 0xFFFF : 0x0000);
    for (int i = 0; i < skidCount; i++) rect(skid[i][0] - ox - 1, skid[i][1] - oy - 1, 3, 3, RGB(24, 24, 28));
  }

  // draws car number n centred on the screen at (cx, cy), pointing along ang
  void drawCar(int n, int cx, int cy, float ang, int sc) {
    const Car &k = CARS[n];
    float c = cosf(ang), s = sinf(ang), hl = k.hl, hw = k.hw;
    int R = 13 * sc;
    for (int j = -R; j <= R; j++)
      for (int i = -R; i <= R; i++) {
        float u = (i * c + j * s) / sc, v = (-i * s + j * c) / sc;  // u forward, v sideways
        float au = fabsf(u), av = fabsf(v);
        float taper = au > hl - 2.5f ? (au - (hl - 2.5f)) * 0.6f : 0;   // rounded nose and tail
        bool wheel = au > hl * 0.4f && au < hl * 0.85f && av > hw - 1.2f && av < hw + 0.8f;
        bool wing = k.wing && u < -hl + 2.2f && u > -hl && av < hw + 0.5f;
        bool body = au <= hl && av <= hw - taper;
        if (!body && !wheel && !wing) continue;
        uint16_t col = k.body;
        if (body && (au > hl - 1 || av > hw - taper - 1)) col = RGB(25, 20, 20);
        if (body && k.stripe && av < 1.4f) col = k.trim;
        if (u > 0 && u < hl * 0.38f && av < hw - 1.5f) col = RGB(90, 190, 255);        // windscreen
        else if (u > -hl * 0.5f && u < -hl * 0.3f && av < hw - 1.5f) col = RGB(50, 90, 130);
        else if (body && u >= -hl * 0.3f && u <= 0 && av < hw - 2) col = k.stripe ? col : k.trim;  // roof
        if (body && u > hl - 3 && u < hl - 1 && av > hw - 3.8f && av < hw - 1.6f)
          col = k.popups ? RGB(90, 90, 90) : RGB(255, 255, 170);
        if (body && u < -hl + 2 && av > hw - 3.5f && av < hw - 1)
          col = handbrake ? RGB(255, 0, 0) : RGB(150, 0, 0);
        if (wing) col = k.trim;
        if (wheel) col = 0x0000;
        px(cx + i, cy + j, col);
      }
  }

  void drawCones(int ox, int oy) {
    for (int i = 0; i < ncone; i++) {
      const Cone &c = cones[i];
      int X = (int)c.x - ox, Y = (int)c.y - oy;
      if (X < -8 || Y < -8 || X > SCR_W + 8 || Y > SCR_H + 8) continue;
      if (c.hit) {                       // knocked over
        rect(X - 4, Y - 1, 9, 4, RGB(255, 110, 0));
        rect(X - 1, Y - 1, 2, 4, 0xFFFF);
      } else {
        rect(X - 3, Y - 3, 7, 7, RGB(255, 110, 0));
        rect(X - 2, Y - 2, 5, 5, 0xFFFF);
        rect(X - 1, Y - 1, 3, 3, RGB(255, 110, 0));
      }
    }
  }

  void drawMinimap() {
    int mx = SCR_W - 70, my = SCR_H - 54;
    shade(mx - 2, my - 2, 68, 52);
    for (int i = 0; i < npath; i += 4) px(mx + path[i][0] / 16, my + path[i][1] / 16, RGB(200, 200, 200));
    rect(mx + (int)x / 16 - 1, my + (int)y / 16 - 1, 4, 4, RGB(255, 190, 20));
  }

  void draw() {
    camx = x + vx * 0.25f; camy = y + vy * 0.25f;
    drawWorld();
    int ox = (int)camx - SCR_W / 2, oy = (int)camy - SCR_H / 2;
    for (auto &p : smoke)
      if (p.life > 0) {
        int r = 2 + (int)((0.5f - p.life) * 12);
        for (int j = -r; j <= r; j++)
          for (int i = -r; i <= r; i++)
            if (i * i + j * j <= r * r && ((i + j) & 1)) px(p.x - ox + i, p.y - oy + j, RGB(200, 200, 205));
      }
    drawCones(ox, oy);
    drawCar(car, (int)(x - camx) + SCR_W / 2, (int)(y - camy) + SCR_H / 2, heading, 1);
    char b[32];
    if (state == TITLE) {
      shade(20, 14, 280, 142);
      ctext(24, "POCKET DRIFT", 5, RGB(255, 190, 20));
      snprintf(b, sizeof(b), "< %s >", TRACKS[track].name); ctext(68, b, 3, 0xFFFF);
      snprintf(b, sizeof(b), "BEST %d", best[track]);       ctext(92, b, 2, RGB(90, 190, 255));
      ctext(114, "TURN DIAL: PICK TRACK", 2, RGB(180, 180, 180));
      ctext(132, "PRESS DIAL: PICK CAR", 2, 0xFFFF);
      return;
    }
    if (state == CARSEL) {
      const Car &k = CARS[car];
      shade(10, 8, 300, 154);
      ctext(16, "PICK YOUR CAR", 2, RGB(255, 190, 20));
      drawCar(car, SCR_W / 2, 62, 0, 4);
      snprintf(b, sizeof(b), "< %s >", k.name); ctext(98, b, 3, 0xFFFF);
      const char *lbl[3] = {"SPEED", "ACCEL", "GRIP"};
      float val[3] = {(k.top - 135) / 45, (k.accel - 115) / 30, (k.grip - 2.0f) / 1.8f};
      for (int i = 0; i < 3; i++) {
        int X = 22 + i * 98;
        text(X, 120, lbl[i], 2, RGB(180, 180, 180));
        rect(X + 42, 122, 44, 6, RGB(70, 70, 70));
        rect(X + 42, 122, (int)(44 * val[i]), 6, RGB(90, 190, 255));
      }
      ctext(142, "PRESS DIAL: START", 2, 0xFFFF);
      return;
    }
    snprintf(b, sizeof(b), "%d", (int)score);                              text(6, 6, b, 3, 0xFFFF);
    if (freeMode()) snprintf(b, sizeof(b), "LAP %d", lap + 1);
    else snprintf(b, sizeof(b), "LAP %d/%d", lap < LAPS ? lap + 1 : LAPS, LAPS);
    text(250, 6, b, 2, 0xFFFF);
    if (freeMode()) { snprintf(b, sizeof(b), "CONES %d", conesHit); text(6, 26, b, 2, RGB(255, 140, 0)); }
    snprintf(b, sizeof(b), "%d:%04.1f", (int)raceTime / 60, fmodf(raceTime, 60)); text(250, 20, b, 2, 0xFFFF);
    snprintf(b, sizeof(b), "%d KMH", (int)sqrtf(vx * vx + vy * vy));       text(6, SCR_H - 16, b, 2, 0xFFFF);
    drawMinimap();
    if (pending >= 1) {
      snprintf(b, sizeof(b), "DRIFT %d X%d", (int)pending, (int)mult);
      ctext(28, b, 3, RGB(255, 190, 20));
    } else if (msgTime > 0) ctext(28, msg, 3, 0xFFFF);
    if (state == COUNTDOWN) {
      snprintf(b, sizeof(b), "%d", (int)ceilf(timer)); ctext(30, b, 8, 0xFFFF);
    } else if (state == PAUSED) {
      shade(50, 45, 220, 80);
      ctext(54, "PAUSED", 4, 0xFFFF);
      ctext(86, "PRESS DIAL: RESUME", 2, 0xFFFF);
      ctext(104, "SIDE KEY: MENU", 2, RGB(180, 180, 180));
    } else if (state == DONE) {
      shade(40, 30, 240, 112);
      ctext(40, "FINISH!", 4, RGB(255, 190, 20));
      snprintf(b, sizeof(b), "SCORE %d", (int)score); ctext(72, b, 3, 0xFFFF);
      snprintf(b, sizeof(b), "TIME %d:%04.1f", (int)raceTime / 60, fmodf(raceTime, 60)); ctext(96, b, 2, 0xFFFF);
      ctext(116, newBest ? "NEW BEST!" : "PRESS DIAL", 2, RGB(90, 190, 255));
    }
  }
};
