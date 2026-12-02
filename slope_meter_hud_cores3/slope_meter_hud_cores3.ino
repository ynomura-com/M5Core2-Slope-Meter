/*
 * M5Stack CoreS3 スロープメーター — 航空機 HUD スタイル
 *  (Core2 版 slope_meter_hud.ino を CoreS3 向けに移植したもの)
 *
 *  中央   : ピッチラダー(ロールに合わせて傾き、ピッチで上下する)+ 水平線 + 固定の機体シンボル
 *  上部   : バンク(ロール)スケール(±45°)とスカイポインタ
 *  左テープ: PITCH 縦スクロールテープ
 *  右テープ: ROLL  縦スクロールテープ
 *  下部   : TILT(総傾斜角)/ 1°未満で "LEVEL" 表示
 *
 *  操作: 画面下部の3つのタッチゾーン(ラベルの位置)をタッチします。
 *   ZERO(左)  : タップ=ゼロ点校正 / 長押し=校正リセット
 *   HOLD(中央): タップ=表示固定
 *   UNIT(右)  : タップ=単位切替(度 ⇔ %勾配)/ 長押し=設置モード切替(縦置き ⇔ 水平置き)
 *
 * ライブラリ: M5Unified / ボード: M5CoreS3
 * 設置モード: UPRIGHT(縦置き: 立てた状態が 0°)/ FLAT(水平置き: 画面を上にして水平が 0°)
 * ゼロ点はモードごとに保存されます。
 */
#include <M5Unified.h>
#include <Preferences.h>

// ---- 設定 ---------------------------------------------------------
// 向きが期待と逆なら 1.0f / -1.0f を切り替えてください
constexpr float SIGN_PITCH = 1.0f;  // 画面が下を向く(上端が手前に倒れる)と +(機首上げ)
constexpr float SIGN_ROLL = 1.0f;   // 画面右端が上がる(反時計回りに傾く)と +
// 水平置きモード用(画面を上にして置いたとき)
constexpr float SIGN_PITCH_FLAT = 1.0f;  // 画面上端が上がると +
constexpr float SIGN_ROLL_FLAT = 1.0f;   // 画面右端が上がると +
constexpr float FILTER_ALPHA = 0.15f;    // ローパス係数(小さいほど滑らか)
constexpr float PPD = 4.0f;              // ピッチラダーの 1° あたりのピクセル数

// ---- レイアウト ---------------------------------------------------
constexpr int W = 320, H = 240;
constexpr int CX = 160, CY = 118;         // 水平線・機体シンボルの中心
constexpr int RA = 94;                    // バンクスケールの半径
constexpr int LAD_X0 = 66, LAD_X1 = 254;  // ラダー表示領域(クリップ)
constexpr int LAD_Y0 = 54, LAD_Y1 = 188;
constexpr int TAPE_TOP = 54, TAPE_BOT = 182;

// ---- 色(HUD グリーン) -------------------------------------------
constexpr uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
constexpr uint16_t C_BG = 0x0000;
constexpr uint16_t C_HUD = rgb565(60, 255, 120);
constexpr uint16_t C_DIM = rgb565(20, 120, 55);
constexpr uint16_t C_AMBER = rgb565(255, 190, 0);
constexpr uint16_t C_RED = rgb565(255, 70, 50);
constexpr uint16_t C_SKY = rgb565(60, 130, 180);    // 水平線より上(空・淡い水色)
constexpr uint16_t C_GROUND = rgb565(140, 96, 52);  // 水平線より下(地表・茶色)

M5Canvas canvas(&M5.Display);
Preferences prefs;

float fax = 0, fay = 0, faz = 1;
enum Mode { MODE_UPRIGHT = 0,
            MODE_FLAT = 1 };
int mode = MODE_UPRIGHT;
float offP[2] = { 0, 0 }, offR[2] = { 0, 0 };  // モードごとのゼロ点
const char *KEY_P[2] = { "up", "fp" };
const char *KEY_R[2] = { "ur", "fr" };
const char *MODE_NAME[2] = { "UPRIGHT", "FLAT" };
const char *BUILD_TAG = "v3-S3";  // ヘッダに表示。どの版が動いているかの確認用
uint32_t toastUntil = 0;          // メッセージの表示期限
char toastText[24] = "";
float pitch = 0, roll = 0, tilt = 0;
bool hold = false;
bool usePercent = false;
bool firstSample = true;

float cr = 1, sr = 0;  // cos / sin(roll)  ラダー回転用

// ------------------------------------------------------------------
uint16_t levelColor(float deg) {
  float a = fabsf(deg);
  if (a < 1.0f) return C_HUD;
  if (a < 5.0f) return C_AMBER;
  return C_RED;
}

float toUnit(float deg) {
  if (!usePercent) return deg;
  return constrain(tanf(deg * DEG_TO_RAD) * 100.0f, -999.0f, 999.0f);
}

void readImu() {
  float ax, ay, az;
  if (!M5.Imu.getAccel(&ax, &ay, &az)) return;
  if (firstSample) {
    fax = ax;
    fay = ay;
    faz = az;
    firstSample = false;
  } else {
    fax += FILTER_ALPHA * (ax - fax);
    fay += FILTER_ALPHA * (ay - fay);
    faz += FILTER_ALPHA * (az - faz);
  }
}

// 角度を -180〜+180 に折り返す
float wrap180(float a) {
  while (a > 180.0f) a -= 360.0f;
  while (a < -180.0f) a += 360.0f;
  return a;
}

// 設置モードごとの角度計算
//  UPRIGHT(縦置き): 重力が画面の Y 軸(上端方向)に沿う姿勢が 0°
//     ロール = 画面内での傾き / ピッチ = 画面の向きの上下(画面が下を向く = 機首上げ)
//  FLAT(水平置き): 画面を上にして水平な姿勢が 0°
//     ピッチ = 上端の上下 / ロール = 右端の上下
void rawAngles(float &p, float &r) {
  if (mode == MODE_UPRIGHT) {
    p = SIGN_PITCH * atan2f(-faz, sqrtf(fax * fax + fay * fay)) * RAD_TO_DEG;
    r = SIGN_ROLL * atan2f(fax, fay) * RAD_TO_DEG;
  } else {
    p = SIGN_PITCH_FLAT * atan2f(fay, sqrtf(fax * fax + faz * faz)) * RAD_TO_DEG;
    r = SIGN_ROLL_FLAT * atan2f(fax, sqrtf(fay * fay + faz * faz)) * RAD_TO_DEG;
  }
}

void showToast(const char *text) {
  snprintf(toastText, sizeof(toastText), "%s", text);
  toastUntil = millis() + 1500;
}

void calibrate() {
  float p, r;
  rawAngles(p, r);
  offP[mode] = p;
  offR[mode] = r;
  prefs.putFloat(KEY_P[mode], offP[mode]);
  prefs.putFloat(KEY_R[mode], offR[mode]);
  showToast("ZERO SET");
  M5.Speaker.tone(2000, 80);
}

void resetCalibration() {
  offP[mode] = offR[mode] = 0;
  prefs.putFloat(KEY_P[mode], 0);
  prefs.putFloat(KEY_R[mode], 0);
  showToast("ZERO RESET");
  M5.Speaker.tone(1000, 150);
}

void toggleMode() {
  mode ^= 1;
  prefs.putInt("mode", mode);
  char mb[24];
  snprintf(mb, sizeof(mb), "MODE: %s", MODE_NAME[mode]);
  showToast(mb);
  M5.Speaker.tone(1500, 60);
}

// ---- 描画ヘルパ ---------------------------------------------------
// ロール分だけ回転した座標系(中心=CX,CY / y は下向き)→ 画面座標
inline void toScreen(float lx, float ly, float &sx, float &sy) {
  sx = CX + lx * cr - ly * sr;
  sy = CY + lx * sr + ly * cr;
}

// 2px 幅の線
void thickLine(float x0, float y0, float x1, float y1, uint16_t c) {
  int ix0 = lroundf(x0), iy0 = lroundf(y0), ix1 = lroundf(x1), iy1 = lroundf(y1);
  canvas.drawLine(ix0, iy0, ix1, iy1, c);
  if (fabsf(x1 - x0) > fabsf(y1 - y0)) canvas.drawLine(ix0, iy0 + 1, ix1, iy1 + 1, c);
  else canvas.drawLine(ix0 + 1, iy0, ix1 + 1, iy1, c);
}

void lineLocal(float lx0, float ly0, float lx1, float ly1, uint16_t c) {
  float x0, y0, x1, y1;
  toScreen(lx0, ly0, x0, y0);
  toScreen(lx1, ly1, x1, y1);
  thickLine(x0, y0, x1, y1, c);
}

// ---- 水平線(0°)・空・地表 -----------------------------------------
void fillTri(float ax, float ay, float bx, float by, float tx, float ty, uint16_t c) {
  canvas.fillTriangle(lroundf(ax), lroundf(ay), lroundf(bx), lroundf(by),
                      lroundf(tx), lroundf(ty), c);
}

void drawGround() {
  canvas.setClipRect(0, 0, W, 218);  // 下のソフトボタン帯は塗らない

  const float E = 700.0f;
  float hy = pitch * PPD;
  float x0, y0, x1, y1, x2, y2, x3, y3, x4, y4, x5, y5;
  toScreen(-E, hy - E, x0, y0);  // 空(水平線より上)
  toScreen(E, hy - E, x1, y1);
  toScreen(E, hy, x2, y2);  // 水平線
  toScreen(-E, hy, x3, y3);
  toScreen(E, hy + E, x4, y4);  // 地表(水平線より下)
  toScreen(-E, hy + E, x5, y5);

  // 水平線より上側(空)と下側(地表)を、ロールに合わせて塗り分ける
  fillTri(x0, y0, x1, y1, x2, y2, C_SKY);
  fillTri(x0, y0, x2, y2, x3, y3, C_SKY);
  fillTri(x3, y3, x2, y2, x4, y4, C_GROUND);
  fillTri(x3, y3, x4, y4, x5, y5, C_GROUND);

  // 0° の水平線(画面全幅)
  thickLine(x3, y3, x2, y2, C_HUD);

  canvas.clearClipRect();
}

// ---- ピッチラダー -------------------------------------------------
void drawLadder() {
  canvas.setClipRect(LAD_X0, LAD_Y0, LAD_X1 - LAD_X0, LAD_Y1 - LAD_Y0);

  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(C_HUD);
  canvas.setTextDatum(middle_center);

  int base = (int)lroundf(pitch / 5.0f) * 5;
  for (int a = base - 25; a <= base + 25; a += 5) {
    if (a == 0 || a > 90 || a < -90) continue;
    float ly = (pitch - a) * PPD;  // 機首上げ → ラダーは下へ
    if (fabsf(ly) > 110) continue;

    bool major = (a % 10 == 0);
    float half = major ? 44.0f : 26.0f;
    const float gap = 18.0f;

    if (a > 0) {
      // 実線 + 端が下向きのティック
      lineLocal(-half, ly, -gap, ly, C_HUD);
      lineLocal(gap, ly, half, ly, C_HUD);
      lineLocal(-half, ly, -half, ly + 7, C_HUD);
      lineLocal(half, ly, half, ly + 7, C_HUD);
    } else {
      // 破線 + 端が上向きのティック
      float span = half - gap;
      for (int k = 0; k < 3; k++) {
        float p0 = gap + span * (0.4f * k);
        float p1 = p0 + span * 0.2f;
        lineLocal(-p1, ly, -p0, ly, C_HUD);
        lineLocal(p0, ly, p1, ly, C_HUD);
      }
      lineLocal(-half, ly, -half, ly - 7, C_HUD);
      lineLocal(half, ly, half, ly - 7, C_HUD);
    }

    if (major) {
      char s[6];
      snprintf(s, sizeof(s), "%d", abs(a));
      float sx, sy;
      toScreen(-(half + 10), ly, sx, sy);
      canvas.drawString(s, lroundf(sx), lroundf(sy));
      toScreen(half + 10, ly, sx, sy);
      canvas.drawString(s, lroundf(sx), lroundf(sy));
    }
  }
  canvas.clearClipRect();
}

// ---- 固定の機体シンボル ------------------------------------------
void drawReticle() {
  canvas.drawCircle(CX, CY, 6, C_HUD);
  canvas.drawCircle(CX, CY, 5, C_HUD);
  for (int o = 0; o < 2; o++) {
    canvas.drawFastHLine(CX - 26, CY + o, 20, C_HUD);
    canvas.drawFastHLine(CX + 7, CY + o, 20, C_HUD);
    canvas.drawFastVLine(CX + o, CY - 16, 10, C_HUD);
  }
  canvas.fillCircle(CX, CY, 1, C_HUD);
}

// ---- バンクスケール ----------------------------------------------
void arcPoint(float deg, float r, int &x, int &y) {
  float rad = deg * DEG_TO_RAD;
  x = lroundf(CX + r * sinf(rad));
  y = lroundf(CY - r * cosf(rad));
}

void drawRollScale() {
  int px, py, qx, qy;
  // 円弧
  for (int d = -45; d < 45; d += 3) {
    arcPoint(d, RA, px, py);
    arcPoint(d + 3, RA, qx, qy);
    canvas.drawLine(px, py, qx, qy, C_HUD);
  }
  // 目盛り
  const int ticks[] = { -45, -30, -20, -10, 0, 10, 20, 30, 45 };
  for (int d : ticks) {
    int len = (d == 0 || abs(d) == 30 || abs(d) == 45) ? 10 : 6;
    arcPoint(d, RA, px, py);
    arcPoint(d, RA - len, qx, qy);
    canvas.drawLine(px, py, qx, qy, C_HUD);
  }
  // 固定インデックス(上、下向き三角)
  canvas.fillTriangle(CX - 5, CY - RA - 12, CX + 5, CY - RA - 12, CX, CY - RA - 2, C_HUD);

  // スカイポインタ(ロールに追従)
  float rr = constrain(roll, -50.0f, 50.0f);
  int tx, ty, b1x, b1y, b2x, b2y;
  arcPoint(rr, RA - 2, tx, ty);
  arcPoint(rr - 4.5f, RA - 14, b1x, b1y);
  arcPoint(rr + 4.5f, RA - 14, b2x, b2y);
  canvas.fillTriangle(tx, ty, b1x, b1y, b2x, b2y, levelColor(roll));
}

// ---- 縦スクロールテープ ------------------------------------------
void drawTape(bool left, const char *label, float v, float deg) {
  const float pxu = usePercent ? 4.0f : 6.0f;
  const int major = usePercent ? 10 : 5;
  const int lineX = left ? 58 : 262;
  const int dir = left ? -1 : 1;

  canvas.setClipRect(left ? 0 : 260, TAPE_TOP, 60, TAPE_BOT - TAPE_TOP);
  canvas.drawFastVLine(lineX, TAPE_TOP, TAPE_BOT - TAPE_TOP, C_HUD);

  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(C_HUD);
  canvas.setTextDatum(left ? middle_right : middle_left);

  float half = (TAPE_BOT - TAPE_TOP) / 2.0f / pxu + 1;
  int k0 = (int)floorf(v - half), k1 = (int)ceilf(v + half);
  for (int k = k0; k <= k1; k++) {
    float y = CY - (k - v) * pxu;
    if (y < TAPE_TOP || y > TAPE_BOT) continue;
    int yy = lroundf(y);
    bool isMajor = (k % major == 0);
    int len = isMajor ? 10 : 5;
    canvas.drawFastHLine(left ? lineX - len : lineX + 1, yy, len, C_HUD);
    if (isMajor) {
      char s[8];
      snprintf(s, sizeof(s), "%d", k);
      canvas.drawString(s, lineX + dir * (len + 3), yy);
    }
  }

  // 読み取りボックス
  char buf[12];
  if (fabsf(v) >= 100) snprintf(buf, sizeof(buf), "%+.0f", v);
  else snprintf(buf, sizeof(buf), "%+.1f", v);

  int bx = left ? 2 : 268;
  canvas.fillRect(bx, CY - 10, 50, 20, C_BG);
  canvas.drawRect(bx, CY - 10, 50, 20, C_HUD);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(levelColor(deg));
  canvas.setTextDatum(middle_center);
  canvas.drawString(buf, bx + 25, CY);
  if (left) canvas.fillTriangle(52, CY - 6, 52, CY + 6, 59, CY, C_HUD);
  else canvas.fillTriangle(268, CY - 6, 268, CY + 6, 261, CY, C_HUD);

  canvas.clearClipRect();

  // ラベル・単位
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(C_HUD);
  canvas.setTextDatum(middle_center);
  canvas.drawString(label, left ? 30 : 290, 44);
  canvas.setTextColor(C_HUD);
  canvas.drawString(usePercent ? "%" : "DEG", left ? 30 : 290, 192);
}

// ---- ヘッダ / フッタ ---------------------------------------------
void drawFrame() {
  canvas.setFont(&fonts::Font0);
  canvas.setTextColor(C_HUD);
  canvas.setTextDatum(top_left);
  canvas.drawString("SLOPE HUD", 4, 3);
  canvas.setTextColor(C_HUD);
  canvas.drawString(MODE_NAME[mode], 66, 3);
  canvas.drawString(BUILD_TAG, 112, 3);

  canvas.setTextDatum(top_right);
  char bat[12];
  snprintf(bat, sizeof(bat), "BAT %d%%", (int)M5.Power.getBatteryLevel());
  canvas.setTextColor(C_HUD);
  canvas.drawString(bat, W - 4, 3);

  if (hold) {
    canvas.drawRect(172, 2, 40, 12, C_AMBER);
    canvas.setTextColor(C_AMBER);
    canvas.setTextDatum(middle_center);
    canvas.drawString("HOLD", 192, 8);
  }

  // TILT / LEVEL アナンシエータ
  canvas.setFont(&fonts::Font4);
  canvas.setTextDatum(middle_center);
  if (tilt < 1.0f) {
    canvas.drawRect(CX - 40, 192, 80, 22, C_HUD);
    canvas.setTextColor(C_HUD);
    canvas.drawString("LEVEL", CX, 203);
  } else {
    float tv = toUnit(tilt);
    char tb[24];
    snprintf(tb, sizeof(tb), "TILT %.1f %s", tv, usePercent ? "%" : "deg");
    canvas.setTextColor(levelColor(tilt));
    canvas.drawString(tb, CX, 203);
  }

  // ソフトボタンラベル
  canvas.drawFastHLine(0, 218, W, C_DIM);
  canvas.drawFastVLine(107, 218, 22, C_DIM);  // タッチゾーンの区切り
  canvas.drawFastVLine(213, 218, 22, C_DIM);
  canvas.setFont(&fonts::Font2);
  canvas.setTextColor(C_HUD);
  canvas.setTextDatum(middle_center);
  canvas.drawString("ZERO", 54, 229);
  canvas.drawString(hold ? "RUN" : "HOLD", 160, 229);
  canvas.drawString(usePercent ? "UNIT:%" : "UNIT:deg", 266, 229);
}

void draw() {
  canvas.fillSprite(C_BG);

  float rr = roll * DEG_TO_RAD;
  cr = cosf(rr);
  sr = sinf(rr);

  drawGround();
  drawLadder();
  drawReticle();
  drawRollScale();
  drawTape(true, "PIT", toUnit(pitch), pitch);
  drawTape(false, "ROL", toUnit(roll), roll);
  drawFrame();

  // 操作直後のメッセージ(ZERO SET / MODE など)
  if ((int32_t)(toastUntil - millis()) > 0) {
    canvas.fillRect(CX - 98, 84, 196, 28, C_BG);
    canvas.drawRect(CX - 98, 84, 196, 28, C_AMBER);
    canvas.setFont(&fonts::Font4);
    canvas.setTextColor(C_AMBER);
    canvas.setTextDatum(middle_center);
    canvas.drawString(toastText, CX, 98);
  }

  canvas.pushSprite(0, 0);
}

// ------------------------------------------------------------------
// ---- 画面下部のタッチゾーン(ボタンA/B/C 相当)-----------------------
//  CoreS3 には画面外のタッチボタンがないので、フッタのラベル位置を3分割して使います。
constexpr int BTN_TOP = 212;       // このY座標より下がタッチゾーン
constexpr uint32_t HOLD_MS = 600;  // 長押しと判定する時間

struct VBtn {
  int x0, x1;       // ゾーンのX範囲 [x0, x1)
  uint32_t t0 = 0;  // 押し始めの時刻
  bool holdFired = false;
  bool clicked = false;  // このフレームでタップが確定した
  bool held = false;     // このフレームで長押しが確定した
};
VBtn vb[3] = { { 0, 107 }, { 107, 213 }, { 213, 320 } };  // 0=ZERO, 1=HOLD, 2=UNIT
int activeBtn = -1;

void updateButtons() {
  for (auto &b : vb) {
    b.clicked = false;
    b.held = false;
  }

  auto t = M5.Touch.getDetail();
  if (t.wasPressed() && t.y >= BTN_TOP) {
    for (int i = 0; i < 3; i++) {
      if (t.x >= vb[i].x0 && t.x < vb[i].x1) {
        activeBtn = i;
        vb[i].t0 = millis();
        vb[i].holdFired = false;
      }
    }
  }
  if (activeBtn >= 0) {
    VBtn &b = vb[activeBtn];
    if (t.isPressed() && !b.holdFired && millis() - b.t0 >= HOLD_MS) {
      b.holdFired = true;
      b.held = true;
    }
    if (t.wasReleased()) {
      if (!b.holdFired) b.clicked = true;
      activeBtn = -1;
    }
  }
}

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);

  // 横長(320x240)でなければ回転を補正
  if (M5.Display.width() < M5.Display.height()) {
    M5.Display.setRotation(M5.Display.getRotation() ^ 1);
  }
  M5.Display.setBrightness(200);

  // 起動直後のスプラッシュ(新しい版が動いているかの確認用)
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::Font4);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(TFT_GREEN);
  M5.Display.drawString("SLOPE HUD", M5.Display.width() / 2, 100);
  M5.Display.drawString(BUILD_TAG, M5.Display.width() / 2, 135);
  delay(1500);

  if (!M5.Imu.isEnabled()) {
    M5.Display.setTextColor(TFT_RED);
    M5.Display.drawString("IMU not found", 10, 10);
    while (true) delay(1000);
  }

  canvas.setColorDepth(16);
  canvas.setPsram(true);
  if (!canvas.createSprite(W, H)) {
    M5.Display.setTextColor(TFT_RED);
    M5.Display.drawString("Sprite alloc failed", 10, 10);
    while (true) delay(1000);
  }

  prefs.begin("slope", false);
  mode = prefs.getInt("mode", MODE_UPRIGHT);
  if (mode != MODE_FLAT) mode = MODE_UPRIGHT;
  for (int i = 0; i < 2; i++) {
    offP[i] = prefs.getFloat(KEY_P[i], 0);
    offR[i] = prefs.getFloat(KEY_R[i], 0);
  }
}

void loop() {
  M5.update();

  updateButtons();
  if (vb[0].held) resetCalibration();
  else if (vb[0].clicked) calibrate();
  if (vb[1].clicked) hold = !hold;
  if (vb[2].held) toggleMode();
  else if (vb[2].clicked) usePercent = !usePercent;

  readImu();

  if (!hold) {
    float p, r;
    rawAngles(p, r);
    pitch = wrap180(p - offP[mode]);
    roll = wrap180(r - offR[mode]);
    tilt = sqrtf(pitch * pitch + roll * roll);
  }

  draw();
  delay(10);
}
