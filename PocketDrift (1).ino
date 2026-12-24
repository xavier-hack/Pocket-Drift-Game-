// Pocket Drift for LilyGO T-Embed CC1101 (ESP32-S3)
// No external libraries: only the ESP32 Arduino core is needed.
//
// Board: ESP32S3 Dev Module | USB CDC On Boot: Enabled | Flash Size: 16MB
//
// Turn dial = steer   Hold dial = handbrake   Side key = pause
#include <SPI.h>
#include <Preferences.h>
#include <driver/i2s.h>
#include <soc/gpio_reg.h>
#include "game.h"

// ---- change these if something looks or feels wrong ----
#define SCREEN_FLIP   true    // false if the picture is upside down
#define SWAP_RED_BLUE false   // true if the car looks blue instead of orange
#define REVERSE_DIAL  false   // true if steering is backwards
#define SOUND_VOLUME  2500    // 0 = silent, max about 20000
#define LED_LEVEL     40      // 0..255

// ---- T-Embed CC1101 pins ----
#define PIN_PWR_EN 15
#define PIN_BL     21
#define PIN_TFT_CS 41
#define PIN_TFT_DC 16
#define PIN_SCK    11
#define PIN_MOSI    9
#define PIN_MISO   10
#define PIN_ENC_A   4
#define PIN_ENC_B   5
#define PIN_ENC_KEY 0
#define PIN_SIDE    6
#define PIN_LEDS   14
#define PIN_BCLK   46
#define PIN_LRCLK  40
#define PIN_DOUT    7

static Game game;
static uint16_t frame[SCR_W * SCR_H];
static uint16_t line[SCR_W];
static Preferences prefs;
static const SPISettings tftSpi(40000000, MSBFIRST, SPI_MODE0);

// ---------- display (ST7789, 170x320 panel used sideways) ----------
static void cmd(uint8_t c, const uint8_t *d = nullptr, int n = 0) {
  SPI.beginTransaction(tftSpi);
  digitalWrite(PIN_TFT_CS, LOW);
  digitalWrite(PIN_TFT_DC, LOW);  SPI.write(c);
  digitalWrite(PIN_TFT_DC, HIGH); if (n) SPI.writeBytes(d, n);
  digitalWrite(PIN_TFT_CS, HIGH);
  SPI.endTransaction();
}

static void tftInit() {
  cmd(0x01); delay(150);          // reset
  cmd(0x11); delay(120);          // wake
  uint8_t fmt = 0x55; cmd(0x3A, &fmt, 1);
  uint8_t mad = (SCREEN_FLIP ? 0xA0 : 0x60) | (SWAP_RED_BLUE ? 0x08 : 0x00);
  cmd(0x36, &mad, 1);
  cmd(0x21);                      // inversion on (IPS)
  cmd(0x13);
  cmd(0x29); delay(20);
}

static void tftPush() {
  const uint8_t ca[4] = {0, 0, (SCR_W - 1) >> 8, (SCR_W - 1) & 0xFF};
  const uint8_t ra[4] = {0, 35, 0, 35 + SCR_H - 1};  // panel starts at row 35
  cmd(0x2A, ca, 4);
  cmd(0x2B, ra, 4);
  SPI.beginTransaction(tftSpi);
  digitalWrite(PIN_TFT_CS, LOW);
  digitalWrite(PIN_TFT_DC, LOW);  SPI.write(0x2C);
  digitalWrite(PIN_TFT_DC, HIGH);
  for (int y = 0; y < SCR_H; y++) {
    for (int x = 0; x < SCR_W; x++) line[x] = __builtin_bswap16(frame[y * SCR_W + x]);
    SPI.writeBytes((const uint8_t *)line, sizeof(line));
  }
  digitalWrite(PIN_TFT_CS, HIGH);
  SPI.endTransaction();
}

// ---------- dial ----------
static volatile int encCount = 0;
static volatile uint8_t encState = 0;
static void IRAM_ATTR encISR() {
  static const DRAM_ATTR int8_t table[16] = {0,-1,1,0, 1,0,0,-1, -1,0,0,1, 0,1,-1,0};
  encState = ((encState << 2) | (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B)) & 0x0F;
  encCount += table[encState];
}
static int readDial() {           // one step per click (2 transitions)
  noInterrupts();
  int steps = encCount / 2;
  encCount -= steps * 2;
  interrupts();
  return REVERSE_DIAL ? -steps : steps;
}

// ---------- LEDs: 8x WS2812, timed with the CPU cycle counter ----------
static void ledsShow(const uint8_t rgb[8][3]) {
  static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
  const uint32_t mhz = getCpuFrequencyMhz();
  const uint32_t t0 = mhz * 35 / 100, t1 = mhz * 80 / 100, period = mhz * 125 / 100;
  portENTER_CRITICAL(&mux);
  for (int i = 0; i < 8; i++) {
    uint32_t grb = ((uint32_t)rgb[i][1] << 16) | ((uint32_t)rgb[i][0] << 8) | rgb[i][2];
    for (int b = 23; b >= 0; b--) {
      uint32_t high = (grb >> b) & 1 ? t1 : t0;
      uint32_t start = ESP.getCycleCount();
      REG_WRITE(GPIO_OUT_W1TS_REG, 1UL << PIN_LEDS);
      while (ESP.getCycleCount() - start < high) {}
      REG_WRITE(GPIO_OUT_W1TC_REG, 1UL << PIN_LEDS);
      while (ESP.getCycleCount() - start < period) {}
    }
  }
  portEXIT_CRITICAL(&mux);
}

static void updateLeds() {
  uint8_t c[8][3] = {{0}};
  if (game.state == COUNTDOWN) {
    for (int i = 0; i < 8; i++) c[i][0] = LED_LEVEL * (game.timer - (int)game.timer);
  } else if (game.state == RACE && game.pending >= 1) {
    int lit = min(8, (int)(game.driftTime * 2) + 1); // fills up as the combo grows
    for (int i = 0; i < lit; i++) { c[i][0] = LED_LEVEL; c[i][1] = i < 5 ? LED_LEVEL / 2 : 0; }
  } else if (game.state == DONE) {
    int p = (millis() / 100) % 8;
    c[p][1] = LED_LEVEL; c[(p + 4) % 8][2] = LED_LEVEL;
  }
  ledsShow(c);
}

// ---------- sound: runs on the other core ----------
static volatile float sndSpeed = 0;
static volatile bool sndDrift = false, sndOn = false;
static void soundTask(void *) {
  static int16_t buf[256];
  float phase = 0; uint32_t noise = 1;
  for (;;) {
    float freq = 45 + sndSpeed * 0.9f;
    for (int i = 0; i < 256; i++) {
      phase += freq / 22050.0f; if (phase >= 1) phase -= 1;
      noise ^= noise << 13; noise ^= noise >> 17; noise ^= noise << 5;
      int s = 0;
      if (sndOn) {
        s = (int)((phase - 0.5f) * SOUND_VOLUME);              // engine
        if (sndDrift) s += (int)(noise % (SOUND_VOLUME + 1)) - SOUND_VOLUME / 2;  // tyres
      }
      buf[i] = s;
    }
    size_t done;
    i2s_write(I2S_NUM_0, buf, sizeof(buf), &done, portMAX_DELAY);
  }
}
static void soundInit() {
  i2s_config_t cfg = {};
  cfg.mode = (i2s_mode_t)(I2S_MODE_MASTER | I2S_MODE_TX);
  cfg.sample_rate = 22050;
  cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_16BIT;
  cfg.channel_format = I2S_CHANNEL_FMT_ONLY_LEFT;
  cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
  cfg.dma_buf_count = 4;
  cfg.dma_buf_len = 256;
  cfg.tx_desc_auto_clear = true;
  i2s_pin_config_t pins = {};
  pins.mck_io_num = I2S_PIN_NO_CHANGE;
  pins.bck_io_num = PIN_BCLK;
  pins.ws_io_num = PIN_LRCLK;
  pins.data_out_num = PIN_DOUT;
  pins.data_in_num = I2S_PIN_NO_CHANGE;
  if (i2s_driver_install(I2S_NUM_0, &cfg, 0, nullptr) != ESP_OK) return;
  i2s_set_pin(I2S_NUM_0, &pins);
  xTaskCreatePinnedToCore(soundTask, "snd", 4096, nullptr, 1, nullptr, 0);
}

// ---------- main ----------
static const char *KEYS[NTRK] = {"best0", "best1", "best2", "best3"};

void setup() {
  pinMode(PIN_PWR_EN, OUTPUT); digitalWrite(PIN_PWR_EN, HIGH);
  // the screen shares SPI with CC1101 (12), SD (13) and nRF24 (44): deselect them all
  for (int p : {12, 13, 44, PIN_TFT_CS}) { pinMode(p, OUTPUT); digitalWrite(p, HIGH); }
  pinMode(PIN_TFT_DC, OUTPUT);
  pinMode(PIN_ENC_A, INPUT_PULLUP); pinMode(PIN_ENC_B, INPUT_PULLUP);
  pinMode(PIN_ENC_KEY, INPUT_PULLUP); pinMode(PIN_SIDE, INPUT_PULLUP);
  delay(50);

  SPI.begin(PIN_SCK, PIN_MISO, PIN_MOSI, -1);
  pinMode(PIN_LEDS, OUTPUT); digitalWrite(PIN_LEDS, LOW);
  tftInit();

  game.fb = frame;
  prefs.begin("drift", false);
  for (int i = 0; i < NTRK; i++) game.best[i] = prefs.getInt(KEYS[i], 0);
  game.load(0);
  game.draw(); tftPush();
  pinMode(PIN_BL, OUTPUT); digitalWrite(PIN_BL, HIGH);

  encState = (digitalRead(PIN_ENC_A) << 1) | digitalRead(PIN_ENC_B);
  attachInterrupt(PIN_ENC_A, encISR, CHANGE);
  attachInterrupt(PIN_ENC_B, encISR, CHANGE);
  soundInit();
}

void loop() {
  static uint32_t last = micros();
  static bool knobWas = false, sideWas = false;
  uint32_t now = micros();
  float dt = (now - last) * 1e-6f;
  if (dt < 0.025f) { delay(1); return; }              // cap at 40 fps
  last = now;
  if (dt > 0.05f) dt = 0.05f;

  bool knob = digitalRead(PIN_ENC_KEY) == LOW, side = digitalRead(PIN_SIDE) == LOW;
  Input in = {readDial(), knob && !knobWas, knob, side && !sideWas};
  knobWas = knob; sideWas = side;

  game.update(in, dt);
  static int saved[NTRK] = {-1, -1, -1, -1};
  if (game.state != RACE && saved[game.track] != game.best[game.track]) {
    saved[game.track] = game.best[game.track];
    prefs.putInt(KEYS[game.track], game.best[game.track]);
  }

  sndOn = game.state == RACE;
  sndSpeed = sqrtf(game.vx * game.vx + game.vy * game.vy);
  sndDrift = game.drifting;

  game.draw();
  tftPush();
  updateLeds();
}
