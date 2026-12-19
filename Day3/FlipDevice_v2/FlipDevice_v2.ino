// ── 資料結構（必須在所有 include 前，避免 Arduino IDE 原型插入問題）
struct ClockData {
  uint16_t year;
  uint8_t  month, day, hour, minute, second, weekday;
};
struct EnvData { int16_t temp, humi; };  // 單位: 0.1°C, 0.1%

/*
 * FlipDevice_v2.ino - 四面翻轉多功能裝置
 *
 * 腳位:
 *   LCD:    CS=D8  DC=D10  RST=D9  (硬體SPI)
 *   ENC:    CLK=A1  DT=A2  SW=A3
 *   ADXL:   X=A0  Y=A6
 *   AHT10:  SDA=A4  SCL=A5
 *   DS1302: DAT=D6  CLK=D7  CE=D5
 *
 * 函式庫: Adafruit ILI9341, Adafruit GFX, Rtc by Makuna
 *         (AHT10 直接用 Wire 讀,不需額外函式庫)
 *
 * ★ 想客製化(鈴聲/顏色/靈敏度)請找下面的「學生可調整區」
 */

#include <SPI.h>
// Serial removed to save Flash
#include <Wire.h>
#include <EEPROM.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ILI9341.h>
#include <ThreeWire.h>
#include <RtcDS1302.h>

// ── 腳位 ─────────────────────────────────────────────────
#define TFT_CS    8
#define TFT_DC   10
#define TFT_RST   9
#define ENC_CLK  A1
#define ENC_DT   A2
#define ENC_SW   A3
#define BUZZER    3
#define ADXL_X   A0
#define ADXL_Y   A6
#define RTC_DAT   6
#define RTC_CLK   7
#define RTC_CE    5

// ── 共用顏色 ─────────────────────────────────────────────
#define CLR_BG    ILI9341_BLACK
#define CLR_LINE  0x2945
#define CLR_GRAY  0x7BEF
#define CLR_TEMP  0xFD20
#define CLR_HUMI  ILI9341_CYAN

// ╔═══════════════════════════════════════════════════════╗
// ║ ★★★ 學生可調整區 ─ 想客製化你的裝置,先改這裡! ★★★    ║
// ╚═══════════════════════════════════════════════════════╝

// ── 音符頻率表 (Hz),寫旋律用 ────────────────────────────
#define NOTE_C5  523   // Do
#define NOTE_D5  587   // Re
#define NOTE_E5  659   // Mi
#define NOTE_F5  698   // Fa
#define NOTE_G5  784   // Sol
#define NOTE_A5  880   // La
#define NOTE_B5  988   // Si
#define NOTE_C6 1047   // 高音 Do
#define NOTE_D6 1175   // 高音 Re
#define NOTE_E6 1319   // 高音 Mi

// ── 鬧鐘鈴聲 ─────────────────────────────────────────────
// 一列一個音 {頻率, 毫秒}; 頻率填 0 = 休止(靜音)
// 整段播完自動從頭循環,直到按旋鈕或響滿 ALARM_RING_SECONDS
// const uint16_t ALARM_MELODY[][2] PROGMEM = {
//   {NOTE_C6, 150}, {0, 100}, {NOTE_C6, 150}, {0, 100},
//   {NOTE_C6, 150}, {0, 500},
// };
// ★ 範例:小星星 ── 想換旋律,把上面整段換成這段(拿掉 //)
const uint16_t ALARM_MELODY[][2] PROGMEM = {
  {NOTE_C5,300},{NOTE_C5,300},{NOTE_G5,300},{NOTE_G5,300},
  {NOTE_A5,300},{NOTE_A5,300},{NOTE_G5,600},{0,300},
  {NOTE_F5,300},{NOTE_F5,300},{NOTE_E5,300},{NOTE_E5,300},
  {NOTE_D5,300},{NOTE_D5,300},{NOTE_C5,600},{0,600},  
  {NOTE_C5,300},{NOTE_C5,300},{NOTE_G5,300},{NOTE_G5,300},
  {NOTE_A5,300},{NOTE_A5,300},{NOTE_G5,600},{0,300},
  {NOTE_F5,300},{NOTE_F5,300},{NOTE_E5,300},{NOTE_E5,300},
  {NOTE_D5,300},{NOTE_D5,300},{NOTE_C5,600},{0,600},
  {NOTE_C5,300},{NOTE_C5,300},{NOTE_G5,300},{NOTE_G5,300},
  {NOTE_A5,300},{NOTE_A5,300},{NOTE_G5,600},{0,300},
  {NOTE_F5,300},{NOTE_F5,300},{NOTE_E5,300},{NOTE_E5,300},
  {NOTE_D5,300},{NOTE_D5,300},{NOTE_C5,600},{0,600},
  {NOTE_C5,300},{NOTE_C5,300},{NOTE_G5,300},{NOTE_G5,300},
  {NOTE_A5,300},{NOTE_A5,300},{NOTE_G5,600},{0,300},
  {NOTE_F5,300},{NOTE_F5,300},{NOTE_E5,300},{NOTE_E5,300},
  {NOTE_D5,300},{NOTE_D5,300},{NOTE_C5,600},{0,600},
};

#define ALARM_RING_SECONDS  60   // 鬧鐘最長響幾秒
#define ALARM_DEF_HOUR       7   // 開機預設的鬧鐘時間
#define ALARM_DEF_MIN       30

// ── 其他可以玩的地方 ─────────────────────────────────────
//   畫面顏色     → 上面的 CLR_xxx (RGB565 格式)
//   翻面靈敏度   → 下面的 ADXL_FLAT_MAX / ADXL_TIMER_DY / ADXL_X_TILT
//   翻面停留時間 → 下面的 FACE_DEBOUNCE_MS (毫秒)
// ╚═══════════════════ 學生可調整區結束 ═══════════════════╝

// ── 全域物件 ─────────────────────────────────────────────
Adafruit_ILI9341 tft(TFT_CS, TFT_DC, TFT_RST);
ThreeWire        rtcWire(RTC_DAT, RTC_CLK, RTC_CE);
RtcDS1302<ThreeWire> Rtc(rtcWire);

// ── 翻面狀態 ─────────────────────────────────────────────
enum Face : int8_t {
  FACE_NONE=-1, FACE_CLOCK=0, FACE_ENVIRON=1,
  FACE_TIMER=2, FACE_SETTINGS=3
};

Face currentFace = FACE_NONE;
Face pendingFace = FACE_NONE;
unsigned long faceChangeTime = 0;
const unsigned long FACE_DEBOUNCE_MS = 800;

// ── ADXL 設定（可依實際翻面方向調整）────────────────────
#define ADXL_THRESHOLD   50    // 觸發閾值 ADC 單位,越大越不靈敏
#define ADXL_CAL_SAMPLES 16   // 校準採樣次數

// ── 翻面偵測閾值（PCB 上重新校正）─────────────────────
// PCB 實際對應: 平放→時鐘 ; |dY|很大→碼表 ; dX正→設定 ; dX負→溫濕度
#define ADXL_FLAT_MAX  35   // 兩軸絕對值均小於此 → 水平(CLOCK)
#define ADXL_TIMER_DY  104   // |dY| 超過此(很大) → TIMER(不分正負)
#define ADXL_X_TILT    35   // dX 為正 → SETTINGS ; dX 為負 → ENVIRON

int adxl_cx = 512, adxl_cy = 512;  // 初始中點,校準後覆蓋

void calibrateADXL() {
  delay(200);
  long sx=0, sy=0;
  for (int i=0; i<ADXL_CAL_SAMPLES; i++) {
    sx += analogRead(ADXL_X);
    sy += analogRead(ADXL_Y);
    delay(10);
  }
  adxl_cx = sx / ADXL_CAL_SAMPLES;
  adxl_cy = sy / ADXL_CAL_SAMPLES;
}

Face detectFace() {
  // 取 4 次平均降低 ADC 雜訊,避免 ENVIRON/SETTINGS 邊界跳動
  int x = 0, y = 0;
  for (uint8_t i = 0; i < 4; i++) {
    x += analogRead(ADXL_X);
    y += analogRead(ADXL_Y);
  }
  x /= 4; y /= 4;
  int dx = x - adxl_cx, dy = y - adxl_cy;
  int ax = abs(dx),     ay = abs(dy);

  if (ax < ADXL_FLAT_MAX && ay < ADXL_FLAT_MAX)  return FACE_CLOCK;    // 平放 → 時鐘
  if (ay > ADXL_TIMER_DY)                        return FACE_TIMER;    // |dY| 很大 → 碼表(不分正負)
  if (dx >  ADXL_X_TILT)                         return FACE_SETTINGS; // dX 正 → 設定
  if (dx < -ADXL_X_TILT)                         return FACE_ENVIRON;  // dX 負 → 溫濕度
  return FACE_NONE;                                                     // 不明確,維持現狀
}

// ── 編碼器 (polling) ─────────────────────────────────────
int8_t        encoderDelta = 0;
static uint8_t lastENCCLK;
unsigned long  lastButtonTime = 0;

void pollEncoder() {
  uint8_t clk = digitalRead(ENC_CLK);
  if (clk != lastENCCLK) {
    delayMicroseconds(500);
    clk = digitalRead(ENC_CLK);
    if (clk != lastENCCLK) {
      if (clk == LOW) {
        if (digitalRead(ENC_DT)==HIGH) encoderDelta++;
        else                           encoderDelta--;
      }
      lastENCCLK = clk;
    }
  }
}

// ── 共用小工具（取代 sprintf 省 Flash）──────────────────
// 兩位數補零輸出
static void print2(uint8_t v) { if (v < 10) tft.print('0'); tft.print(v); }
// 印數值後補空白(蓋掉舊的較長數字,搭配背景色文字)
static void printPad(int v) { tft.print(v); tft.print(F("    ")); }
// 印 0.1 單位數值,格式 "25.3" (含負號)
static void printT01(int16_t v) {
  if (v < 0) { tft.print('-'); v = -v; }
  tft.print(v / 10); tft.print('.'); tft.print(v % 10);
}
// 印「度」符號(°):用畫小圓圈,不靠字型字元(各字型 ° 的編碼不一,常顯示不出來)。
// 呼叫前先 setCursor 到位置;畫完游標自動移到圈圈右邊,方便接著印 C。
static void printDegree(uint8_t r, uint16_t col) {
  int16_t x = tft.getCursorX(), y = tft.getCursorY();
  tft.drawCircle(x + r + 1, y + r + 1, r, col);   // 圈圈靠左上
  tft.setCursor(x + 2 * (r + 1) + 1, y);
}

// ════ 字模 ════
// 自製中文字模 16x16 (PROGMEM)
// 每字 32 bytes, 行優先, MSB first

// 字集: 年月日星期一二三四五六溫度濕
// 共 14 字,佔 Flash 448 bytes

const uint8_t chineseFont[] PROGMEM = {
  // [00] U+5E74 '年'
  0x00, 0x00, 0x04, 0x00, 0x0C, 0x00, 0x0F, 0xFC, 0x10, 0x80, 0x30, 0x80, 0x2F, 0xF8, 0x08, 0x80, 0x08, 0x80, 0x08, 0x80, 0x3F, 0xFC, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00, 0x00,
  // [01] U+6708 '月'
  0x0F, 0xF8, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x0F, 0xF8, 0x08, 0x18, 0x08, 0x18, 0x0F, 0xF8, 0x18, 0x18, 0x10, 0x18, 0x10, 0x18, 0x20, 0x10, 0x20, 0x70, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [02] U+65E5 '日'
  0x00, 0x00, 0x1F, 0xF8, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x1F, 0xF8, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x18, 0x08, 0x1F, 0xF8, 0x18, 0x08, 0x00, 0x00, 0x00, 0x00,
  // [03] U+661F '星'
  0x00, 0x00, 0x1F, 0xF8, 0x10, 0x08, 0x1F, 0xF8, 0x10, 0x08, 0x1F, 0xF8, 0x09, 0x80, 0x09, 0x80, 0x1F, 0xF8, 0x21, 0x80, 0x0F, 0xF8, 0x01, 0x80, 0x01, 0x80, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00,
  // [04] U+671F '期'
  0x12, 0x00, 0x12, 0x7C, 0x3F, 0x44, 0x12, 0x44, 0x1E, 0x7C, 0x12, 0x44, 0x12, 0x44, 0x1E, 0x44, 0x12, 0x7C, 0x3F, 0x44, 0x10, 0x44, 0x12, 0x44, 0x33, 0x84, 0x20, 0x9C, 0x00, 0x00, 0x00, 0x00,
  // [05] U+4E00 '一'
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [06] U+4E8C '二'
  0x00, 0x00, 0x00, 0x00, 0x1F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [07] U+4E09 '三'
  0x00, 0x00, 0x00, 0x00, 0x1F, 0xF8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0xF0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [08] U+56DB '四'
  0x00, 0x00, 0x3F, 0xFC, 0x22, 0x44, 0x22, 0x44, 0x22, 0x44, 0x22, 0x44, 0x22, 0x44, 0x24, 0x44, 0x2C, 0x74, 0x28, 0x04, 0x20, 0x04, 0x3F, 0xFC, 0x20, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [09] U+4E94 '五'
  0x00, 0x00, 0x1F, 0xF8, 0x01, 0x00, 0x03, 0x00, 0x02, 0x00, 0x1F, 0xF0, 0x02, 0x10, 0x02, 0x10, 0x02, 0x10, 0x02, 0x30, 0x04, 0x20, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  // [10] U+516D '六'
  0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x80, 0x00, 0x00, 0x3F, 0xFC, 0x00, 0x00, 0x00, 0x00, 0x04, 0x20, 0x04, 0x30, 0x08, 0x10, 0x18, 0x18, 0x10, 0x08, 0x30, 0x04, 0x20, 0x04, 0x00, 0x00,
  // [11] U+6EAB '溫'
  0x00, 0x00, 0x00, 0x00, 0x1B, 0xF8, 0x0A, 0x48, 0x02, 0x48, 0x02, 0xA8, 0x32, 0x08, 0x03, 0xF8, 0x00, 0x00, 0x03, 0xFC, 0x0A, 0xAC, 0x12, 0xAC, 0x32, 0xAC, 0x27, 0xFC, 0x00, 0x00, 0x00, 0x00,
  // [12] U+5EA6 '度'
  0x00, 0x00, 0x00, 0x80, 0x00, 0x80, 0x1F, 0xFC, 0x12, 0x10, 0x1F, 0xFC, 0x12, 0x10, 0x12, 0x10, 0x13, 0xF0, 0x10, 0x00, 0x1F, 0xF8, 0x22, 0x10, 0x21, 0xE0, 0x21, 0xE0, 0x2E, 0x1C, 0x00, 0x00,
  // [13] U+6FD5 '濕'
  0x00, 0x00, 0x33, 0xF8, 0x0B, 0xF8, 0x02, 0x08, 0x03, 0xF8, 0x31, 0x10, 0x12, 0x90, 0x07, 0x38, 0x01, 0x90, 0x0B, 0xBC, 0x10, 0x00, 0x12, 0xA8, 0x24, 0xA4, 0x24, 0x84, 0x00, 0x00, 0x00, 0x00,
};

// 查表:輸入 Unicode codepoint,回傳字模 index (-1=不存在)
int8_t chineseFontIndex(uint16_t code) {
  static const uint16_t table[] PROGMEM = {
    0x5E74,  // '年'
    0x6708,  // '月'
    0x65E5,  // '日'
    0x661F,  // '星'
    0x671F,  // '期'
    0x4E00,  // '一'
    0x4E8C,  // '二'
    0x4E09,  // '三'
    0x56DB,  // '四'
    0x4E94,  // '五'
    0x516D,  // '六'
    0x6EAB,  // '溫'
    0x5EA6,  // '度'
    0x6FD5,  // '濕'
  };
  for (uint8_t i = 0; i < 14; i++)
    if (pgm_read_word(&table[i]) == code) return i;
  return -1;
}
// ── 中文繪製 ─────────────────────────────────────────────
void drawChinese(Adafruit_GFX& g,int16_t x,int16_t y,uint16_t code,uint16_t col){
  int8_t idx=chineseFontIndex(code); if(idx<0)return;
  const uint8_t* p=chineseFont+(uint16_t)idx*32;
  for(uint8_t r=0;r<16;r++){
    uint16_t b=((uint16_t)pgm_read_byte(p+r*2)<<8)|pgm_read_byte(p+r*2+1);
    for(uint8_t c=0;c<16;c++) if(b&(0x8000>>c)) g.drawPixel(x+c,y+r,col);
  }
}
// (drawChineseStr 已移除:全部改用 codepoint 直接呼叫 drawChinese,省 Flash/RAM)

// ════ 時鐘面 ════
// ── DS1302 (依函式庫取消對應區塊) ─────────────────────────
// === Makuna RtcDS1302 ===
// #include <ThreeWire.h>
// #include <RtcDS1302.h>
// ThreeWire rtcWire(7, 6, A3);   // IO, SCLK, CE
// RtcDS1302<ThreeWire> Rtc(rtcWire);
// ── Henning Karlsen DS1302 ──
// #include <DS1302.h>
// DS1302 rtc(A3, 7, 6);          // RST, IO, CLK

ClockData readRTC() {
  RtcDateTime n = Rtc.GetDateTime();
  ClockData t;
  t.year    = n.Year();
  t.month   = n.Month();
  t.day     = n.Day();
  t.hour    = n.Hour();
  t.minute  = n.Minute();
  t.second  = n.Second();
  t.weekday = n.DayOfWeek();    // 0=日,與 WDAY_CP 對應
  return t;
}

void writeRTC(const ClockData& t) {
  Rtc.SetDateTime(RtcDateTime(t.year, t.month, t.day, t.hour, t.minute, 0));
}

// ── 顏色 ─────────────────────────────────────────────────
#define CLR_TIME  ILI9341_WHITE
#define CLR_DATE  ILI9341_CYAN
#define CLR_WEEK  ILI9341_YELLOW

// ── 7-Segment 參數 (置中確認: margin=12, colon center=x160) ──
#define DW    60   // 每個數字格寬
#define DH   199   // 數字高 (y=38~237)
#define CLK_T   9   // 筆畫厚度
#define Y0    38   // 數字區頂端

#define X_D0   12   // 十位 (時)
#define X_D1   80   // 個位 (時)
#define X_COL 150   // 冒號起點; 中心 x=160
#define X_D2  180   // 十位 (分)
#define X_D3  248   // 個位 (分)
#define CCX   160   // 冒號中心 = 畫面正中

// segment bits: 6=top 5=tl 4=tr 3=mid 2=bl 1=br 0=bot
static const uint8_t SEG_MAP[10] PROGMEM = {
  0x77, 0x12, 0x5D, 0x5B, 0x3A,
  0x6B, 0x6F, 0x52, 0x7F, 0x7B
};

// ── 畫 7-segment ─────────────────────────────────────────
static void clk_drawSeg(int16_t dx, uint8_t seg, uint16_t col) {
  const int16_t hH  = DH / 2;
  const int16_t mid = Y0 + hH;
  if (seg & 0x40) tft.fillRect(dx+CLK_T,    Y0,       DW-2*CLK_T, CLK_T,      col); // top
  if (seg & 0x20) tft.fillRect(dx,      Y0+CLK_T,     CLK_T,  hH-2*CLK_T, col); // tl
  if (seg & 0x10) tft.fillRect(dx+DW-CLK_T, Y0+CLK_T,     CLK_T,  hH-2*CLK_T, col); // tr
  if (seg & 0x08) tft.fillRect(dx+CLK_T,    mid-CLK_T/2,  DW-2*CLK_T, CLK_T,      col); // mid
  if (seg & 0x04) tft.fillRect(dx,      mid+CLK_T/2,  CLK_T,  hH-CLK_T/2-1, col); // bl
  if (seg & 0x02) tft.fillRect(dx+DW-CLK_T, mid+CLK_T/2,  CLK_T,  hH-CLK_T/2-1, col); // br
  if (seg & 0x01) tft.fillRect(dx+CLK_T,    Y0+DH-CLK_T,  DW-2*CLK_T, CLK_T,      col); // bot
}

// ── 畫單一數字 (清除後重繪) ─────────────────────────────
static void clk_drawDigit(int16_t dx, uint8_t d, uint16_t col) {
  tft.fillRect(dx, Y0, DW, DH, CLR_BG);
  if (d == 1) {
    // "1" 置中:不靠右,畫在格子中間
    const int16_t cx = dx + DW / 2;
    const int16_t hw = CLK_T + 2;
    const int16_t hH = DH / 2;
    tft.fillRect(cx - hw/2, Y0 + CLK_T,         hw, hH - 2*CLK_T,   col); // 上
    tft.fillRect(cx - hw/2, Y0 + hH + CLK_T/2,  hw, hH - CLK_T/2-1, col); // 下
  } else {
    clk_drawSeg(dx, pgm_read_byte(&SEG_MAP[d]), col);
  }
}

// ── 冒號 (每秒閃爍) ──────────────────────────────────────
static void clk_drawColon(bool on) {
  uint16_t col = on ? CLR_TIME : CLR_BG;
  tft.fillCircle(CCX, Y0 + 55,  10, col);   // DH*0.28 = 55.72
  tft.fillCircle(CCX, Y0 + 125, 10, col);   // DH*0.63 = 125.37
}

// ── 星期對照 (codepoint, PROGMEM) ────────────────────────
static const uint16_t WDAY_CP[7] PROGMEM = {
  0x65E5,0x4E00,0x4E8C,0x4E09,0x56DB,0x4E94,0x516D  // 日一二三四五六
};

// ── 畫上方資訊列 ─────────────────────────────────────────
static uint8_t  p_wday=99, p_day=99, p_mon=99;
static uint16_t p_yr=0;

static void clk_drawTopBar(const ClockData& t, bool force) {
  if (!force && t.weekday==p_wday && t.day==p_day &&
      t.month==p_mon && t.year==p_yr) return;

  tft.fillRect(0, 0, 320, 35, CLR_BG);
  tft.drawFastHLine(0, 35, 320, CLR_LINE);

  // 左: 星期X
  drawChinese(tft, 16, 10, 0x661F, CLR_WEEK);   // 星
  drawChinese(tft, 32, 10, 0x671F, CLR_WEEK);   // 期
  drawChinese(tft, 48, 10, pgm_read_word(&WDAY_CP[t.weekday % 7]), CLR_WEEK);

  // 右: 2026年05月11日 (右對齊, 總寬144px)
  int16_t x = 320 - 16 - 144;
  tft.setTextSize(2);
  tft.setTextColor(CLR_DATE);

  tft.setCursor(x,10); tft.print(t.year);       x+=48;
  drawChinese(tft, x, 10, 0x5E74, CLR_DATE);    x+=16;   // 年
  tft.setCursor(x,10); print2(t.month);         x+=24;
  drawChinese(tft, x, 10, 0x6708, CLR_DATE);    x+=16;   // 月
  tft.setCursor(x,10); print2(t.day);
  drawChinese(tft, x+24, 10, 0x65E5, CLR_DATE);          // 日

  p_wday=t.weekday; p_day=t.day; p_mon=t.month; p_yr=t.year;
}

// ── 畫時間 (逐位比對,只更新有變化的) ───────────────────
static uint8_t p_ht=99, p_hu=99, p_mt=99, p_mu=99;
static bool    p_colon=true;

static void clk_drawTime(const ClockData& t, bool force) {
  uint8_t ht = t.hour   / 10,  hu = t.hour   % 10;
  uint8_t mt = t.minute / 10,  mu = t.minute % 10;
  bool    colonOn = (t.second % 2 == 0);

  if (force || ht!=p_ht) { clk_drawDigit(X_D0, ht, CLR_TIME); p_ht=ht; }
  if (force || hu!=p_hu) { clk_drawDigit(X_D1, hu, CLR_TIME); p_hu=hu; }
  if (force || mt!=p_mt) { clk_drawDigit(X_D2, mt, CLR_TIME); p_mt=mt; }
  if (force || mu!=p_mu) { clk_drawDigit(X_D3, mu, CLR_TIME); p_mu=mu; }
  if (force || colonOn!=p_colon) { clk_drawColon(colonOn); p_colon=colonOn; }
}

// ── Face callbacks ───────────────────────────────────────
void clk_enter() {
  tft.setRotation(3);           // 時鐘面方向
  tft.fillScreen(CLR_BG);
  p_ht=99; p_hu=99; p_mt=99; p_mu=99;
  p_wday=99; p_day=99; p_mon=99; p_yr=0;
  p_colon=true;
  ClockData t = readRTC();
  clk_drawTopBar(t, true);
  clk_drawTime(t, true);
}

void clk_update() {
  static uint32_t lastRead = 0;
  if (millis() - lastRead < 500) return;
  lastRead = millis();
  ClockData t = readRTC();
  clk_drawTopBar(t, false);
  clk_drawTime(t, false);
}

void clk_exit()      { }
void clk_turn(int d) { /* 預留: 切換 12/24 制 */ }
void clk_click()     { /* 預留: 進入校時模式 */ }

// ════ 溫濕度面 ════
// #include <Adafruit_AHTX0.h>
// Adafruit_AHTX0 aht;

// ── 顏色 ─────────────────────────────────────────────────

// ── 版面常數 (portrait 240×320) ───────────────────────────
// textSize(8) = 48×64px   textSize(9) = 54×72px
// textSize(4) = 24×32px   textSize(2) = 12×16px
// textSize(1) =  6× 8px

// ─ 溫度區 ─
#define T_LABEL_Y   10    // "溫度" 標題 y
#define T_LINE1_Y   25    // 標題下分隔線
#define T_NUM_Y     38    // 整數數字 top
#define T_LINE2_Y  128    // 數字下分隔線
#define T_INFO_Y   135    // min/max 文字 y
#define T_BAR_Y    145    // 溫度 bar y
#define T_BAR_H      9
#define T_DIV_Y    158    // 上下區分隔線

// ─ 濕度區 ─
#define H_LABEL_Y  170    // "濕度" 標題 y (= T_DIV_Y + 12)
#define H_LINE1_Y  183
#define H_NUM_Y    201    // 濕度數字 top (垂直置中於 186~287)
#define H_LINE2_Y  287
#define H_INFO_Y   294
#define H_BAR_Y    303
#define H_BAR_H      9

#define BAR_X   10
#define BAR_W  220        // 左右各留 10px

// ── 資料 ─────────────────────────────────────────────────

static int16_t min_t =  990, max_t = -990;   // 0.1°C 單位
static int16_t min_h = 1000, max_h =    0;   // 0.1% 單位

// ── AHT10 原生 I2C 讀取（取代 Adafruit_AHTX0,純整數,省大量 Flash）──
#define AHT_ADDR 0x38

void ahtBegin() {
  delay(20);
  Wire.beginTransmission(AHT_ADDR);
  Wire.write(0xE1); Wire.write(0x08); Wire.write(0x00);  // 初始化+校準
  Wire.endTransmission();
  delay(10);
}

// ── 非阻塞讀取 ───────────────────────────────────────────
// 量測需 ~80ms。若在這裡等待會卡住整個 loop,造成旋鈕/按鈕沒反應。
// 改成:觸發後立刻返回,由 loop 每圈呼叫 ahtService() 檢查,時間到再讀回 g_env。
// 其他程式一律讀 g_env 這個最新值,不再呼叫會卡住的讀取。
EnvData  g_env = {250, 500};        // 最近一次有效值(預設 25.0°C / 50.0%)
static uint32_t ahtTrigAt   = 0;
static bool     ahtWaiting  = false;
static uint32_t ahtNextTrig = 0;

void ahtService() {
  uint32_t now = millis();
  if (!ahtWaiting) {
    if (now >= ahtNextTrig) {              // 觸發新量測
      Wire.beginTransmission(AHT_ADDR);
      Wire.write(0xAC); Wire.write(0x33); Wire.write(0x00);
      Wire.endTransmission();
      ahtTrigAt = now; ahtWaiting = true;
    }
  } else if (now - ahtTrigAt >= 80) {      // 量測完成 → 讀回
    uint8_t b[6] = {0};
    Wire.requestFrom((uint8_t)AHT_ADDR, (uint8_t)6);
    for (uint8_t i = 0; i < 6 && Wire.available(); i++) b[i] = Wire.read();
    uint32_t hr = ((uint32_t)b[1] << 12) | ((uint32_t)b[2] << 4) | (b[3] >> 4);
    uint32_t tr = ((uint32_t)(b[3] & 0x0F) << 16) | ((uint32_t)b[4] << 8) | b[5];
    g_env.humi = (int16_t)((hr * 1000UL) >> 20);          // 0.1%
    g_env.temp = (int16_t)(((tr * 2000UL) >> 20) - 500);  // 0.1°C
    ahtWaiting = false;
    ahtNextTrig = now + 500;               // 每 ~0.5 秒量一次
  }
}

// ── 快取 ─────────────────────────────────────────────────
static int16_t p_ti=-999, p_td=-1, p_hi=-1;
static int16_t p_mnt=9999, p_mxt=-9999, p_mnh=9999, p_mxh=-9999;

// ── 靜態元素 (enter 時畫一次) ─────────────────────────────
static void env_drawStatic() {
  // 上下分隔
  tft.drawFastHLine(0, T_DIV_Y, 240, CLR_LINE);
  // 溫度區
  tft.drawFastHLine(BAR_X, T_LINE1_Y, BAR_W, CLR_LINE);
  tft.drawFastHLine(BAR_X, T_LINE2_Y, BAR_W, CLR_LINE);
  // 濕度區
  tft.drawFastHLine(BAR_X, H_LINE1_Y, BAR_W, CLR_LINE);
  tft.drawFastHLine(BAR_X, H_LINE2_Y, BAR_W, CLR_LINE);
  // 標題 (置中 x=120-16=104,兩個中文字=32px)
  drawChinese(tft, 104, T_LABEL_Y, 0x6EAB, CLR_TEMP);  // 溫
  drawChinese(tft, 120, T_LABEL_Y, 0x5EA6, CLR_TEMP);  // 度
  drawChinese(tft, 104, H_LABEL_Y, 0x6FD5, CLR_HUMI);  // 濕
  drawChinese(tft, 120, H_LABEL_Y, 0x5EA6, CLR_HUMI);  // 度
  // Bar 外框
  tft.drawRect(BAR_X, T_BAR_Y, BAR_W, T_BAR_H, CLR_GRAY);
  tft.drawRect(BAR_X, H_BAR_Y, BAR_W, H_BAR_H, CLR_GRAY);
}

// ── 畫溫度數字 ────────────────────────────────────────────
// t: 0.1°C 單位 (例: 253 = 25.3°C)
static void env_drawTemp(int16_t t, bool force) {
  int16_t ti = t / 10;
  int8_t  td = (int8_t)abs(t % 10);
  if (!force && ti == p_ti && td == p_td) return;

  tft.fillRect(0, T_LINE1_Y+1, 240, T_LINE2_Y-T_LINE1_Y-2, CLR_BG);

  int16_t ta = ti < 0 ? -ti : ti;
  uint8_t ilen = (ti < 0 ? 1 : 0) + (ta >= 100 ? 3 : ta >= 10 ? 2 : 1);
  int16_t intW = ilen * 48;              // textSize(8): 48px/char

  bool showDec = (ti >= -9 && ti <= 99);
  int16_t decW = showDec ? 48 : 0;      // ".X": 2 chars × 24px (textSize 4)

  int16_t startX = (240 - intW - decW) / 2;
  if (startX < 4) startX = 4;

  tft.setTextColor(CLR_TEMP);

  // 整數
  tft.setTextSize(8);
  tft.setCursor(startX, T_NUM_Y);
  tft.print(ti);

  if (showDec) {
    // 小數: 底部對齊整數
    tft.setTextSize(4);
    tft.setCursor(startX + intW, T_NUM_Y + 64 - 32);
    tft.print('.'); tft.print(td);
  }

  // °C: 右下角 textSize(2)
  tft.setTextSize(2);
  // °C 緊接小數後；showDec=false 時接在整數後，確保不超出畫面
  int16_t unitX = startX + intW + (showDec ? decW : 0);
  if (unitX + 24 > 236) unitX = 236 - 24;  // 防止超出右邊
  tft.setCursor(unitX, T_NUM_Y + 64 - 16 - 2);
  printDegree(3, CLR_TEMP); tft.print('C');

  p_ti = ti; p_td = td;
}

// ── 畫濕度數字 ────────────────────────────────────────────
// h: 0.1% 單位 (例: 680 = 68.0%)
static void env_drawHumi(int16_t h, bool force) {
  int16_t hi = (h + 5) / 10;   // 四捨五入到整數 %
  hi = constrain(hi, 0, 100);
  if (!force && hi == p_hi) return;

  tft.fillRect(0, H_LINE1_Y+1, 240, H_LINE2_Y-H_LINE1_Y-2, CLR_BG);

  uint8_t digs = hi >= 100 ? 3 : hi >= 10 ? 2 : 1;

  // textSize(9): 54px/char,動態置中
  int16_t numW  = digs * 54;
  int16_t startX = (240 - numW) / 2;

  tft.setTextSize(9);
  tft.setTextColor(CLR_HUMI);
  tft.setCursor(startX, H_NUM_Y);
  tft.print(hi);

  // %: 右側底部 textSize(2)
  tft.setTextSize(2);
  tft.setCursor(startX + numW + 2, H_NUM_Y + 72 - 16);
  tft.print("%");

  p_hi = hi;
}

// ── 畫資訊列 ─────────────────────────────────────────────
// t: 0.1°C, h: 0.1%
static void env_drawInfo(int16_t t, int16_t h, bool force) {
  bool changed = force
    || min_t!=p_mnt || max_t!=p_mxt
    || min_h!=p_mnh || max_h!=p_mxh;
  if (!changed) return;

  // 清除兩個資訊區
  tft.fillRect(0, T_LINE2_Y+1, 240, T_DIV_Y-T_LINE2_Y-1,   CLR_BG);
  tft.fillRect(0, H_LINE2_Y+1, 240, 320-H_LINE2_Y-1,        CLR_BG);
  tft.drawRect(BAR_X, T_BAR_Y, BAR_W, T_BAR_H, CLR_GRAY);
  tft.drawRect(BAR_X, H_BAR_Y, BAR_W, H_BAR_H, CLR_GRAY);

  tft.setTextSize(1);

  // 溫度 min/max (近似置中,區域已清除)
  tft.setTextColor(CLR_TEMP);
  tft.setCursor(72, T_INFO_Y);
  tft.print(F("L:")); printT01(min_t);
  tft.print(F(" H:")); printT01(max_t);
  printDegree(1, CLR_TEMP); tft.print('C');

  // 濕度 min/max
  tft.setTextColor(CLR_HUMI);
  tft.setCursor(84, H_INFO_Y);
  tft.print(F("L:")); tft.print(min_h/10); tft.print('%');
  tft.print(F("  H:")); tft.print(max_h/10); tft.print('%');

  // 溫度 bar (0~50°C): t 單位 0.1°C, 故分母 500
  int16_t tf = constrain((int16_t)((long)(BAR_W-2) * t / 500), 0, BAR_W-2);
  tft.fillRect(BAR_X+1, T_BAR_Y+1, tf,       T_BAR_H-2, CLR_TEMP);
  tft.fillRect(BAR_X+1+tf, T_BAR_Y+1, BAR_W-2-tf, T_BAR_H-2, CLR_BG);

  // 濕度 bar (0~100%): h 單位 0.1%, 故分母 1000
  int16_t hf = constrain((int16_t)((long)(BAR_W-2) * h / 1000), 0, BAR_W-2);
  tft.fillRect(BAR_X+1, H_BAR_Y+1, hf,       H_BAR_H-2, CLR_HUMI);
  tft.fillRect(BAR_X+1+hf, H_BAR_Y+1, BAR_W-2-hf, H_BAR_H-2, CLR_BG);

  p_mnt = min_t; p_mxt = max_t; p_mnh = min_h; p_mxh = max_h;
}

// ── Face callbacks ───────────────────────────────────────
void env_enter() {
  tft.setRotation(2);           // portrait 180度
  tft.fillScreen(CLR_BG);
  p_ti=-999; p_td=-1; p_hi=-1;
  p_mnt=9999; p_mxt=-9999; p_mnh=9999; p_mxh=-9999;
  env_drawStatic();
  EnvData d = g_env;
  min_t = max_t = d.temp; min_h = max_h = d.humi;
  env_drawTemp(d.temp, true);
  env_drawHumi(d.humi, true);
  env_drawInfo(d.temp, d.humi, true);
}

void env_update() {
  static uint32_t last = 0;
  if (millis() - last < 2000) return;
  last = millis();
  EnvData d = g_env;
  if (d.temp < min_t) min_t = d.temp;
  if (d.temp > max_t) max_t = d.temp;
  if (d.humi < min_h) min_h = d.humi;
  if (d.humi > max_h) max_h = d.humi;
  env_drawTemp(d.temp, false);
  env_drawHumi(d.humi, false);
  env_drawInfo(d.temp, d.humi, false);
}

void env_exit()      { }
void env_turn(int d) { /* 預留: 切換 °C/°F */ }
void env_click()     { /* 預留: 重置最低/最高 */ }

// ════ 計時面（精簡版）════
static uint32_t tim_start_ms = 0;
static uint32_t tim_accum_ms = 0;
static bool     tim_running  = false;
static uint8_t  tim_p_m=99, tim_p_s=99, tim_p_cs=99;

// 右上角狀態徽章
static void tim_drawStatus() {
  uint16_t bg = tim_running ? ILI9341_GREEN : CLR_GRAY;
  tft.fillRoundRect(252, 3, 60, 16, 4, bg);
  tft.setTextSize(1);
  tft.setTextColor(ILI9341_BLACK);
  tft.setCursor(tim_running ? 273 : 270, 7);
  tft.print(tim_running ? F("RUN") : F("STOP"));
}

static void tim_drawFull() {
  tft.fillScreen(CLR_BG);
  // 標題帶(與設定面同風格)
  tft.fillRect(0, 0, 320, 22, CLR_LINE);
  tft.setTextSize(2);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(8, 4); tft.print(F("TIMER"));
  tim_drawStatus();
  // 分隔線 + 底部操作提示
  tft.drawFastHLine(40, 196, 240, CLR_LINE);
  tft.setTextSize(1);
  tft.setTextColor(CLR_GRAY);
  tft.setCursor(73, 218); tft.print(F("click:start/stop   turn:reset"));
  tim_p_m=99; tim_p_s=99; tim_p_cs=99;
}

static void tim_drawTime(uint32_t ms) {
  uint8_t m  = ms/60000;
  uint8_t s  = (ms%60000)/1000;
  uint8_t cs = (ms%1000)/10;

  if (m!=tim_p_m || s!=tim_p_s) {
    // 分:秒 textSize(7)=42x56, "00:00"=210px 置中
    tft.fillRect(55,72,210,56,CLR_BG);
    tft.setTextSize(7); tft.setTextColor(ILI9341_WHITE);
    tft.setCursor(55,72);
    print2(m); tft.print(':'); print2(s);
    tim_p_m=m; tim_p_s=s;
  }
  if (cs!=tim_p_cs) {
    // 百分秒 textSize(3)=18x24, ".00"=54px 置中
    tft.fillRect(133,146,54,24,CLR_BG);
    tft.setTextSize(3); tft.setTextColor(CLR_TEMP);
    tft.setCursor(133,146);
    tft.print('.'); print2(cs);
    tim_p_cs=cs;
  }
}

void tim_enter() {
  tft.setRotation(1);           // 碼表面方向(與時鐘相反180度)
  tim_drawFull();
  uint32_t ms=tim_accum_ms+(tim_running?millis()-tim_start_ms:0);
  tim_drawTime(ms);
}
void tim_update() {
  static uint32_t last=0;
  if (millis()-last < 50) return; last=millis();
  uint32_t ms=tim_accum_ms+(tim_running?millis()-tim_start_ms:0);
  tim_drawTime(ms);
}
void tim_exit() { }
void tim_turn(int d) {
  if (tim_running) return;        // 計時中不歸零,避免誤觸
  tim_accum_ms = 0;               // 歸零
  tim_drawTime(0);                // 立刻重畫 00:00.00
}
void tim_click() {
  if (tim_running) {
    tim_accum_ms+=millis()-tim_start_ms;
    tim_running=false;
    tone(BUZZER, NOTE_G5, 60);      // 停止:低音短嗶
  } else {
    tim_start_ms=millis();
    tim_running=true;
    tone(BUZZER, NOTE_C6, 60);      // 開始:高音短嗶
  }
  tim_drawStatus();
}

// ════ 設定面 ════
// 全域設定(預設值在「學生可調整區」;實際值在第一次設定後存於 EEPROM)
bool    alarm_enabled = false;
uint8_t alarm_hour    = ALARM_DEF_HOUR;
uint8_t alarm_minute  = ALARM_DEF_MIN;

// ── 鬧鐘設定存 EEPROM(斷電/重開機後仍保留)─────────────
// addr0=識別碼 0xA5(判斷是否存過), addr1=開關, addr2=時, addr3=分
void loadAlarm() {
  if (EEPROM.read(0) != 0xA5) return;     // 還沒存過 → 沿用上面的預設值
  alarm_enabled = EEPROM.read(1);
  alarm_hour    = EEPROM.read(2);
  alarm_minute  = EEPROM.read(3);
}
void saveAlarm() {                         // update 只在值有變才寫,保護 EEPROM 壽命
  EEPROM.update(0, 0xA5);
  EEPROM.update(1, alarm_enabled);
  EEPROM.update(2, alarm_hour);
  EEPROM.update(3, alarm_minute);
}

// 鬧鐘響鈴狀態(由 loop 檢查與停止)
bool     alarmRinging = false;
uint32_t alarmStart   = 0;
bool     alarmFired   = false;   // 該分鐘已觸發過,避免重複響
uint8_t  alarmMelIdx  = 0;       // 旋律播放進度
uint32_t alarmMelNext = 0;       // 下一個音符的時間點

// ── 編輯狀態 ─────────────────────────────────────────────
// set_field: 0=未編輯
//   鬧鐘: 1=開關 2=時 3=分
//   時鐘: 4=年 5=月 6=日 7=時 8=分
static uint8_t   set_field = 0;
static uint8_t   set_sel   = 0;   // 未編輯時選擇的區塊: 0=ALARM 1=CLOCK
static ClockData set_tmp;

// ── 版面 y 座標 ──────────────────────────────────────────
#define SET_ALM_Y    40   // 鬧鐘列
#define SET_CLK_Y    76   // 時鐘列
#define SET_TEST_Y   96   // 鈴聲測試列
#define SET_HINT_Y  112   // 操作提示列

static void set_fieldColor(uint8_t f) {
  if (set_field == f) tft.setTextColor(ILI9341_BLACK, ILI9341_YELLOW);
  else                tft.setTextColor(ILI9341_WHITE, CLR_BG);
}

// 區塊標題(被選取或編輯中顯示黃色箭頭)
static void set_drawHeaders() {
  tft.setTextSize(1);
  bool selA = (set_field == 0 && set_sel == 0) || (set_field >= 1 && set_field <= 3);
  tft.setTextColor(selA ? ILI9341_YELLOW : CLR_GRAY, CLR_BG);
  tft.setCursor(12, 28); tft.print(selA ? F("> ALARM") : F("  ALARM"));
  bool selC = (set_field == 0 && set_sel == 1) || (set_field >= 4);
  tft.setTextColor(selC ? ILI9341_YELLOW : CLR_GRAY, CLR_BG);
  tft.setCursor(12, 64); tft.print(selC ? F("> CLOCK") : F("  CLOCK"));
  bool selT = (set_field == 0 && set_sel == 2);
  tft.setTextColor(selT ? ILI9341_YELLOW : CLR_GRAY, CLR_BG);
  tft.setCursor(12, SET_TEST_Y); tft.print(selT ? F("> TEST RING") : F("  TEST RING"));
}

static void set_drawAlarm() {
  tft.setTextSize(2);
  tft.setCursor(24, SET_ALM_Y);
  set_fieldColor(1); tft.print(alarm_enabled ? F("ON ") : F("OFF"));
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print(' ');
  set_fieldColor(2); print2(alarm_hour);
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print(':');
  set_fieldColor(3); print2(alarm_minute);
}

static void set_drawClock() {
  ClockData t = (set_field >= 4) ? set_tmp : readRTC();
  tft.setTextSize(2);
  tft.setCursor(24, SET_CLK_Y);
  set_fieldColor(4); tft.print(t.year);
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print('-');
  set_fieldColor(5); print2(t.month);
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print('-');
  set_fieldColor(6); print2(t.day);
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print(' ');
  set_fieldColor(7); print2(t.hour);
  tft.setTextColor(CLR_GRAY, CLR_BG); tft.print(':');
  set_fieldColor(8); print2(t.minute);
}

static void set_drawHint() {
  tft.setTextSize(1);
  tft.setTextColor(set_field ? ILI9341_YELLOW : CLR_GRAY, CLR_BG);
  tft.setCursor(24, SET_HINT_Y);
  if      (set_field)     tft.print(F("turn:+/-  click:next   "));
  else if (set_sel == 2)  tft.print(F("click: test the melody "));
  else                    tft.print(F("turn:select  click:edit"));
}

void set_enter() {
  tft.setRotation(0);           // portrait 240x320
  tft.fillScreen(CLR_BG);

  // ── 標題帶 ───────────────────────────────────────────
  tft.fillRect(0, 0, 240, 22, CLR_LINE);
  tft.setTextSize(2);
  tft.setTextColor(ILI9341_WHITE);
  tft.setCursor(72, 4); tft.print(F("SETTINGS"));

  // ── ALARM / CLOCK 設定區 ─────────────────────────────
  set_field = 0;
  set_drawHeaders();
  set_drawAlarm();
  set_drawClock();
  set_drawHint();

  // ── 感測器監視區 (移到提示列下方,避免與提示重疊) ────────
  tft.drawFastHLine(0, 126, 240, CLR_LINE);
  tft.setTextSize(1);
  tft.setTextColor(CLR_GRAY);
  tft.setCursor(24, 130); tft.print(F("[ Sensor Monitor ]"));

  // 靜態標籤：左欄 x=2, 值 x=62; 右欄 x=126, 值 x=150
  tft.setCursor(  2, 144); tft.print(F("Center cx:"));
  tft.setCursor(126, 144); tft.print(F("cy:"));
  tft.setCursor(  2, 156); tft.print(F("Raw     X:"));
  tft.setCursor(126, 156); tft.print(F("Y:"));
  tft.setCursor(  2, 168); tft.print(F("Delta  dX:"));
  tft.setCursor(126, 168); tft.print(F("dY:"));
  tft.setCursor(  2, 180); tft.print(F("AHT10   T:"));
  tft.setCursor(126, 180); tft.print(F("H:"));
  tft.setCursor(  2, 192); tft.print(F("Threshold:"));
  tft.setCursor(126, 192); tft.print(F("Detected:"));
}

void set_update() {
  static uint32_t last = 0;
  if (millis() - last < 500) return;
  last = millis();

  int rx = analogRead(ADXL_X), ry = analogRead(ADXL_Y);
  tft.setTextSize(1);

  // ADXL center (白色)
  tft.setTextColor(ILI9341_WHITE, CLR_BG);
  tft.setCursor( 62, 144); printPad(adxl_cx);
  tft.setCursor(150, 144); printPad(adxl_cy);

  // ADXL raw (綠色)
  tft.setTextColor(ILI9341_GREEN, CLR_BG);
  tft.setCursor( 62, 156); printPad(rx);
  tft.setCursor(150, 156); printPad(ry);

  // ADXL delta (黃色,若超過閾值顯示紅色)
  int dx = rx - adxl_cx, dy = ry - adxl_cy;
  tft.setTextColor(abs(dx)>=ADXL_THRESHOLD ? ILI9341_RED : ILI9341_YELLOW, CLR_BG);
  tft.setCursor( 62, 168); printPad(dx);
  tft.setTextColor(abs(dy)>=ADXL_THRESHOLD ? ILI9341_RED : ILI9341_YELLOW, CLR_BG);
  tft.setCursor(150, 168); printPad(dy);

  // AHT10
  EnvData d = g_env;
  tft.fillRect(62, 180, 62, 8, CLR_BG);     // 先清溫度欄(含舊的度圈),避免殘影
  tft.setTextColor(CLR_TEMP, CLR_BG);
  tft.setCursor( 62, 180); printT01(d.temp);
  printDegree(1, CLR_TEMP); tft.print('C');
  tft.setTextColor(CLR_HUMI, CLR_BG);
  tft.setCursor(150, 180); tft.print(d.humi/10); tft.print(F("%   "));

  // 閾值 + 即時偵測結果(方便對著各面確認判斷)
  tft.setTextColor(CLR_GRAY, CLR_BG);
  tft.setCursor( 62, 192); printPad(ADXL_THRESHOLD);
  tft.setTextColor(ILI9341_CYAN, CLR_BG);
  tft.setCursor(150, 192);
  switch (detectFace()) {
    case FACE_CLOCK:    tft.print(F("CLOCK  ")); break;
    case FACE_ENVIRON:  tft.print(F("ENVIRON")); break;
    case FACE_TIMER:    tft.print(F("TIMER  ")); break;
    case FACE_SETTINGS: tft.print(F("SETTING")); break;
    default:            tft.print(F("NONE   ")); break;
  }

  // 未編輯時讓時鐘列跟著 RTC 走
  if (set_field == 0) set_drawClock();
}
void set_exit() {
  // 編輯鬧鐘到一半翻走:本分鐘不觸發,並把設定存進 EEPROM
  if (set_field >= 1 && set_field <= 3) { alarmFired = true; saveAlarm(); }
  set_field = 0;
}
void set_turn(int d) {
  if (set_field == 0) {                       // 未編輯:三區塊循環選擇
    set_sel = (set_sel + (d > 0 ? 1 : 2)) % 3;  // 0=ALARM 1=CLOCK 2=TEST
    set_drawHeaders();
    set_drawHint();
    return;
  }
  int v;
  switch (set_field) {
    case 1: alarm_enabled = !alarm_enabled; break;
    case 2: v = alarm_hour   + d; alarm_hour   = v < 0 ? 23 : v > 23 ? 0 : v; break;
    case 3: v = alarm_minute + d; alarm_minute = v < 0 ? 59 : v > 59 ? 0 : v; break;
    case 4: v = set_tmp.year   + d; set_tmp.year   = constrain(v, 2020, 2099); break;
    case 5: v = set_tmp.month  + d; set_tmp.month  = v < 1 ? 12 : v > 12 ? 1 : v; break;
    case 6: v = set_tmp.day    + d; set_tmp.day    = v < 1 ? 31 : v > 31 ? 1 : v; break;
    case 7: v = set_tmp.hour   + d; set_tmp.hour   = v < 0 ? 23 : v > 23 ? 0 : v; break;
    case 8: v = set_tmp.minute + d; set_tmp.minute = v < 0 ? 59 : v > 59 ? 0 : v; break;
  }
  if (set_field <= 3) set_drawAlarm(); else set_drawClock();
}
void set_click() {
  if (set_field == 0) {                       // 進入編輯 / 觸發
    if (set_sel == 0) set_field = 1;          // 鬧鐘
    else if (set_sel == 1) { set_tmp = readRTC(); set_field = 4; }  // 時鐘
    else {                                    // TEST RING:立刻播放鈴聲
      alarmRinging = true;
      alarmStart = millis(); alarmMelIdx = 0; alarmMelNext = 0;
      return;                                 // 不重畫設定列(畫面不變),按旋鈕即停
    }
  } else if (set_field <= 3) {                // 鬧鐘編輯中(即時生效)
    if (++set_field > 3) {
      set_field = 0;
      alarmFired = true;   // 剛調完的這一分鐘不響(下一分鐘自動恢復)
      saveAlarm();         // 存進 EEPROM,重開機後仍保留
    }
  } else {                                    // 時鐘編輯中
    if (++set_field > 8) { writeRTC(set_tmp); set_field = 0; }  // 寫入 DS1302
  }
  set_drawHeaders();
  set_drawAlarm();
  set_drawClock();
  set_drawHint();
}


// ── Face 介面 ─────────────────────────────────────────────
typedef void (*VoidFn)();
typedef void (*IntFn)(int);
struct FaceHandler { VoidFn onEnter,onUpdate,onExit; IntFn onTurn; VoidFn onClick; };

const FaceHandler faces[4] = {
  {clk_enter, clk_update, clk_exit, clk_turn, clk_click},
  {env_enter, env_update, env_exit, env_turn, env_click},
  {tim_enter, tim_update, tim_exit, tim_turn, tim_click},
  {set_enter, set_update, set_exit, set_turn, set_click},
};

void switchToFace(Face f) {
  if (currentFace!=FACE_NONE) faces[currentFace].onExit();
  currentFace=f; tft.fillScreen(CLR_BG); faces[f].onEnter();
}

void setup() {
  tft.begin(); tft.setRotation(1); tft.fillScreen(CLR_BG);
  pinMode(ENC_CLK,INPUT_PULLUP); pinMode(ENC_DT,INPUT_PULLUP);
  pinMode(ENC_SW,INPUT_PULLUP);
  pinMode(BUZZER, OUTPUT); digitalWrite(BUZZER, LOW);
  lastENCCLK = digitalRead(ENC_CLK);
  Wire.begin(); ahtBegin();
  Rtc.Begin();
  if (!Rtc.IsDateTimeValid()) Rtc.SetDateTime(RtcDateTime(__DATE__,__TIME__));
  if (!Rtc.GetIsRunning()) Rtc.SetIsRunning(true);
  Rtc.SetIsWriteProtected(false);
  loadAlarm();              // 讀回上次存的鬧鐘設定(若有)
  delay(300); calibrateADXL();
  switchToFace(FACE_CLOCK);   // 開機一律先顯示時鐘面(之後翻面才切換)
}

void loop() {
  pollEncoder();
  ahtService();             // 非阻塞更新溫濕度(不卡 loop,旋鈕/按鈕才會即時)
  int8_t d=encoderDelta; encoderDelta=0;
  if (d && currentFace!=FACE_NONE) faces[currentFace].onTurn(d);
  // 按鈕改用「邊緣觸發」:只在剛按下的那一瞬間(HIGH→LOW)觸發一次,按著不放不會連發
  static uint8_t lastSW = HIGH;
  uint8_t sw = digitalRead(ENC_SW);
  if (lastSW==HIGH && sw==LOW && millis()-lastButtonTime>200) {
    lastButtonTime=millis();
    if (alarmRinging) {                       // 鬧鐘響的時候按一下
      alarmRinging=false; noTone(BUZZER);     // 按旋鈕即停止響鈴
    }
    else if (currentFace!=FACE_NONE) faces[currentFace].onClick();
  }
  lastSW = sw;

  // ── 鬧鐘檢查 (每秒一次) ─────────────────────────────────
  static uint32_t lastAlarmChk = 0;
  if (alarm_enabled && millis()-lastAlarmChk >= 1000) {
    lastAlarmChk = millis();
    ClockData t = readRTC();
    // 正在設定面編輯鬧鐘(欄位1~3)時不觸發,避免轉到一半掃過現在時間就響
    bool editingAlarm = (currentFace==FACE_SETTINGS && set_field>=1 && set_field<=3);
    if (t.hour==alarm_hour && t.minute==alarm_minute) {
      if (editingAlarm) alarmFired = true;   // 視為已觸發,本分鐘不再響
      else if (!alarmFired) {
        alarmFired=true; alarmRinging=true;
        alarmStart=millis(); alarmMelIdx=0; alarmMelNext=0;
      }
    } else alarmFired = false;
  }
  // ── 響鈴:依 ALARM_MELODY 音符表循環播放(非阻塞) ────────
  if (alarmRinging) {
    if (millis()-alarmStart > ALARM_RING_SECONDS*1000UL) {
      alarmRinging=false; noTone(BUZZER);
    } else if (millis() >= alarmMelNext) {
      uint16_t f  = pgm_read_word(&ALARM_MELODY[alarmMelIdx][0]);
      uint16_t ms = pgm_read_word(&ALARM_MELODY[alarmMelIdx][1]);
      if (f) tone(BUZZER, f); else noTone(BUZZER);
      alarmMelNext = millis() + ms;
      alarmMelIdx = (alarmMelIdx + 1) % (sizeof(ALARM_MELODY)/sizeof(ALARM_MELODY[0]));
    }
  }
  Face f=detectFace();
  if (f!=currentFace && f!=FACE_NONE) {
    if (f!=pendingFace) { pendingFace=f; faceChangeTime=millis(); }
    else if (millis()-faceChangeTime>FACE_DEBOUNCE_MS) {
      switchToFace(f); pendingFace=FACE_NONE;
    }
  } else pendingFace=FACE_NONE;
  if (currentFace!=FACE_NONE) faces[currentFace].onUpdate();
}
