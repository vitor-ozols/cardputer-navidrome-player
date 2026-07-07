#include <Arduino.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <MD5Builder.h>
#include <M5Cardputer.h>
#include <M5GFX.h>
#include <SPI.h>
#include <SD.h>
#include <FS.h>
#include <AudioFileSourceHTTPStream.h>
#include <AudioFileSourceBuffer.h>
#include <AudioGeneratorMP3.h>
#include <AudioOutput.h>
#include <ArduinoJson.h>
#include <vector>
#include <algorithm>
#include <math.h>

#include <lgfx/v1/panel/Panel_LCD.hpp>

#define EXT_LCD_SCK    40
#define EXT_LCD_MOSI   14
#define EXT_LCD_MISO   39
#define EXT_LCD_CS     5
#define EXT_LCD_DC     6
#define EXT_LCD_RST    3
#define EXT_SD_CS      12

struct Panel_ILI9341_Local : public lgfx::v1::Panel_LCD {
  Panel_ILI9341_Local() {
    _cfg.memory_width = _cfg.panel_width = 240;
    _cfg.memory_height = _cfg.panel_height = 320;
  }

 protected:
  const uint8_t* getInitCommands(uint8_t listno) const override {
    static constexpr uint8_t list0[] = {
        0xC0, 1, 0x23,
        0xC1, 1, 0x10,
        0xC5, 2, 0x3E, 0x28,
        0xC7, 1, 0x86,
        0x3A, 1, 0x55,
        0xB1, 2, 0x00, 0x18,
        0xB6, 3, 0x08, 0x82, 0x27,
        0xE0,15, 0x0F,0x31,0x2B,0x0C,0x0E,0x08,0x4E,0xF1,0x37,0x07,0x10,0x03,0x0E,0x09,0x00,
        0xE1,15, 0x00,0x0E,0x14,0x03,0x11,0x07,0x31,0xC1,0x48,0x08,0x0F,0x0C,0x31,0x36,0x0F,
        CMD_SLPOUT, 0 + CMD_INIT_DELAY, 120,
        CMD_IDMOFF, 0,
        CMD_DISPON, 0 + CMD_INIT_DELAY, 100,
        0xFF, 0xFF,
    };
    return listno == 0 ? list0 : nullptr;
  }
};

class LGFX_ILI9341 : public lgfx::v1::LGFX_Device {
  Panel_ILI9341_Local panel;
  lgfx::v1::Bus_SPI bus;

 public:
  LGFX_ILI9341() {
    auto b = bus.config();
    b.spi_host = SPI3_HOST;
    b.spi_mode = 0;
    b.freq_write = 40000000;
    b.freq_read = 16000000;
    b.spi_3wire = true;
    b.use_lock = true;
    b.dma_channel = 1;
    b.pin_sclk = EXT_LCD_SCK;
    b.pin_mosi = EXT_LCD_MOSI;
    b.pin_miso = -1;
    b.pin_dc = EXT_LCD_DC;
    bus.config(b);
    panel.setBus(&bus);

    auto p = panel.config();
    p.pin_cs = EXT_LCD_CS;
    p.pin_rst = EXT_LCD_RST;
    p.bus_shared = true;
    p.readable = false;
    p.invert = false;
    p.rgb_order = false;
    p.dlen_16bit = false;
    p.memory_width = 240;
    p.memory_height = 320;
    p.panel_width = 240;
    p.panel_height = 320;
    p.offset_x = 0;
    p.offset_y = 0;
    p.offset_rotation = 4;
    p.dummy_read_pixel = 8;
    p.dummy_read_bits = 1;
    panel.config(p);
    setPanel(&panel);
  }
};

class AudioOutputM5Speaker : public AudioOutput {
 public:
  explicit AudioOutputM5Speaker(m5::Speaker_Class* speaker, uint8_t virtual_channel = 0)
      : speaker_(speaker), virtual_channel_(virtual_channel) {}

  bool begin() override { return true; }

  bool ConsumeSample(int16_t sample[2]) override {
    if (buffer_index_ < tri_buf_size) {
      tri_buffer_[tri_index_][buffer_index_++] = sample[0];
      tri_buffer_[tri_index_][buffer_index_++] = sample[1];
      return true;
    }
    flush();
    return false;
  }

  void flush() override {
    if (buffer_index_ == 0) return;
    speaker_->playRaw(tri_buffer_[tri_index_], buffer_index_, hertz, true, 1, virtual_channel_);
    tri_index_ = (tri_index_ + 1) % 3;
    buffer_index_ = 0;
  }

  bool stop() override {
    flush();
    speaker_->stop(virtual_channel_);
    for (size_t i = 0; i < 3; ++i) memset(tri_buffer_[i], 0, sizeof(tri_buffer_[i]));
    return true;
  }

 private:
  static constexpr size_t tri_buf_size = 640;
  m5::Speaker_Class* speaker_;
  uint8_t virtual_channel_;
  int16_t tri_buffer_[3][tri_buf_size] = {};
  size_t tri_index_ = 0;
  size_t buffer_index_ = 0;
};

struct AppConfig {
  String wifiSsid;
  String wifiPass;
  String baseUrl = "http://raspberry-more/music";
  String username;
  String password;
  String streamFormat = "mp3";
  int maxBitRate = 192;
  int volume = 180;
  bool showPasswords = false;
};

struct SongItem {
  String id;
  String title;
  String artist;
  String album;
  int duration = 0;
  bool starred = false;
};

struct AlbumItem {
  String id;
  String name;
  String artist;
  int year = 0;
  bool starred = false;
};

struct ArtistItem {
  String id;
  String name;
  int albumCount = 0;
};

struct PlaylistItem {
  String id;
  String name;
  int songCount = 0;
};

enum IconKind : uint8_t {
  ICON_NONE = 0,
  ICON_PLAY,
  ICON_QUEUE,
  ICON_ARTIST,
  ICON_ALBUM,
  ICON_PLAYLIST,
  ICON_STAR,
  ICON_SEARCH,
  ICON_RANDOM,
  ICON_WIFI,
  ICON_SERVER,
  ICON_REFRESH,
  ICON_FOLDER,
  ICON_NOTE,
  ICON_SETTINGS
};

struct SearchResults {
  std::vector<ArtistItem> artists;
  std::vector<AlbumItem> albums;
  std::vector<SongItem> songs;
};

struct PlaybackState {
  std::vector<SongItem> queue;
  int currentIndex = -1;
  bool shuffle = false;
  bool repeatAll = true;
  bool repeatOne = false;
  bool paused = false;
  String status = "Parado";
} g_playback;

static constexpr uint16_t C_BG = TFT_BLACK;
static constexpr uint16_t C_FG = TFT_WHITE;
static constexpr uint16_t C_DIM = 0x4228u;
static constexpr uint16_t C_SELBG = 0x0338u;
static constexpr uint16_t C_SELFG = TFT_WHITE;
static constexpr uint16_t C_TITBG = 0x000Bu;
static constexpr uint16_t C_TITFG = 0x07FFu;
static constexpr uint16_t C_HNTBG = 0x1082u;
static constexpr uint16_t C_HNTFG = 0x7BCFu;
static constexpr uint16_t C_OK = 0x07E0u;
static constexpr uint16_t C_ERR = TFT_RED;
static constexpr uint16_t C_WARN = TFT_YELLOW;

static constexpr int DW = 320;
static constexpr int DH = 240;
static constexpr int TITLEH = 20;
static constexpr int HINTH = 12;
static constexpr int LH = 18;
static constexpr int BODYY = TITLEH + 2;
static constexpr int BODYH = DH - TITLEH - HINTH - 4;
static constexpr char KUP = ';';
static constexpr char KDOWN = '.';
static constexpr char KLEFT = ',';
static constexpr char KRIGHT = '/';

static constexpr const char* APP_DIR = "/Navidrome";
static constexpr const char* CFG_PATH = "/Navidrome/config.cfg";
static constexpr uint8_t AUDIO_CHANNEL = 0;
static constexpr int PREALLOCATE_BUFFER_SIZE = 8 * 1024;
static constexpr int PREALLOCATE_CODEC_SIZE = 29192;

LGFX_ILI9341 AppDisplay;
SPIClass sdSPI(HSPI);
AppConfig g_cfg;
bool g_sdOk = false;
bool g_wifiOk = false;
unsigned long g_lastStatusRefresh = 0;
bool g_screensSleeping = false;

AudioOutputM5Speaker g_audioOut(&M5Cardputer.Speaker, AUDIO_CHANNEL);
AudioGeneratorMP3* g_decoder = nullptr;
AudioFileSourceHTTPStream* g_stream = nullptr;
AudioFileSourceBuffer* g_streamBuffer = nullptr;
void* g_preallocBuffer = nullptr;
void* g_preallocCodec = nullptr;
volatile int g_requestedTrackIndex = -2;
bool g_decoderStoppedNaturally = false;

struct MenuRow {
  String label;
  String sub;
  uint8_t icon;
  uint16_t iconColor;

  MenuRow() : icon(ICON_NONE), iconColor(0) {}
  MenuRow(const String& labelIn, const String& subIn, uint8_t iconIn = ICON_NONE, uint16_t iconColorIn = 0)
      : label(labelIn), sub(subIn), icon(iconIn), iconColor(iconColorIn) {}
};

void updateStatusPanel(bool force);
void showMessage(const char* title, const String& body, uint16_t color = C_FG);
void saveConfig();
char pollChar();
bool handleGlobalShortcut(char c);
void applyVolumeChange(int delta);
void setScreensSleeping(bool sleeping);
bool fetchArtists(std::vector<ArtistItem>& out, String& err);
bool fetchArtistAlbums(const String& artistId, std::vector<AlbumItem>& out, String& err);
bool fetchAlbumTracks(const String& albumId, std::vector<SongItem>& out, String& err);
bool fetchAlbumList(const String& type, int size, int offset, std::vector<AlbumItem>& out, String& err);
bool fetchRandomSongs(int size, std::vector<SongItem>& out, String& err);
bool fetchStarredSongs(std::vector<SongItem>& songs, std::vector<AlbumItem>& albums, String& err);
bool fetchPlaylists(std::vector<PlaylistItem>& out, String& err);
bool fetchPlaylistSongs(const String& playlistId, std::vector<SongItem>& out, String& err);
bool searchNavidrome(const String& query, SearchResults& out, String& err);
bool setSongStarred(const SongItem& song, bool starred, String& err);
void playQueueIndex(int index);
int nextQueueIndex();
int previousQueueIndex();
void openNowPlaying();
void openQueue();
void browseArtists();
void browseAlbums();
void browsePlaylists();
void browseStarred();
void browseRandom();
void openSearch();
void openWiFiConfig();
void openServerConfig();
void openSettings();

struct WiFiNetworkItem {
  String ssid;
  int32_t rssi = 0;
  wifi_auth_mode_t auth = WIFI_AUTH_OPEN;
};

template <typename T>
void addIfObjectOrArray(JsonVariantConst node, T&& fn) {
  if (node.isNull()) return;
  if (node.is<JsonArrayConst>()) {
    for (JsonVariantConst item : node.as<JsonArrayConst>()) fn(item);
    return;
  }
  if (node.is<JsonObjectConst>()) fn(node);
}

String trimCopy(const String& s) {
  String out = s;
  out.trim();
  return out;
}

String safeText(const String& s, const char* fallback = "") {
  return s.length() ? s : String(fallback);
}

String urlEncode(const String& input) {
  static const char hex[] = "0123456789ABCDEF";
  String out;
  out.reserve(input.length() * 3);
  for (size_t i = 0; i < input.length(); ++i) {
    uint8_t c = static_cast<uint8_t>(input[i]);
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      out += static_cast<char>(c);
    } else {
      out += '%';
      out += hex[(c >> 4) & 0x0F];
      out += hex[c & 0x0F];
    }
  }
  return out;
}

String joinUrl(const String& base, const String& path) {
  String normalized = base;
  while (normalized.endsWith("/")) normalized.remove(normalized.length() - 1);
  if (path.startsWith("/")) return normalized + path;
  return normalized + "/" + path;
}

String authQuery() {
  String salt = String((uint32_t)esp_random(), HEX);
  MD5Builder md5;
  md5.begin();
  md5.add(g_cfg.password + salt);
  md5.calculate();
  String token = md5.toString();
  return "u=" + urlEncode(g_cfg.username) +
         "&t=" + token +
         "&s=" + salt +
         "&v=1.16.1&c=M5Navidrome&f=json";
}

String apiUrl(const String& endpoint, const String& extra = "") {
  String url = joinUrl(g_cfg.baseUrl, "/rest/" + endpoint + ".view?" + authQuery());
  if (extra.length()) url += "&" + extra;
  return url;
}

String streamUrl(const SongItem& song) {
  String extra = "id=" + urlEncode(song.id) +
                 "&format=" + urlEncode(g_cfg.streamFormat) +
                 "&maxBitRate=" + String(g_cfg.maxBitRate) +
                 "&estimateContentLength=true";
  return apiUrl("stream", extra);
}

String ellipsize(const String& s, size_t maxLen) {
  if (s.length() <= maxLen) return s;
  return s.substring(0, maxLen - 3) + "...";
}

void lcdQuiesce() {
  AppDisplay.endWrite();
  AppDisplay.waitDisplay();
  digitalWrite(EXT_LCD_CS, HIGH);
}

bool isConfigured() {
  return g_cfg.baseUrl.length() && g_cfg.username.length() && g_cfg.password.length();
}

void titleBar(const char* title) {
  AppDisplay.fillRect(0, 0, DW, TITLEH, C_TITBG);
  AppDisplay.setTextSize(2);
  AppDisplay.setTextColor(C_TITFG, C_TITBG);
  AppDisplay.setCursor(4, 2);
  AppDisplay.print(title);
  AppDisplay.setTextSize(1);
  AppDisplay.setTextColor(g_wifiOk ? C_OK : C_ERR, C_TITBG);
  AppDisplay.setCursor(DW - 34, 6);
  AppDisplay.print(g_wifiOk ? "WiFi" : "Off");
}

void hintBar(const char* hint) {
  int y = DH - HINTH;
  AppDisplay.fillRect(0, y, DW, HINTH, C_HNTBG);
  AppDisplay.setTextSize(1);
  AppDisplay.setTextColor(C_HNTFG, C_HNTBG);
  AppDisplay.setCursor(3, y + 1);
  AppDisplay.print(hint);
}

void screenInit(const char* title, const char* hint) {
  AppDisplay.fillScreen(C_BG);
  titleBar(title);
  hintBar(hint);
  AppDisplay.setTextSize(2);
  AppDisplay.setTextColor(C_FG, C_BG);
}

void setScreensSleeping(bool sleeping) {
  g_screensSleeping = sleeping;
  if (sleeping) {
    AppDisplay.setBrightness(0);
    M5Cardputer.Display.setBrightness(0);
    return;
  }

  AppDisplay.setBrightness(128);
  M5Cardputer.Display.setBrightness(96);
  updateStatusPanel(true);
}

void applyVolumeChange(int delta) {
  g_cfg.volume = std::max(0, std::min(255, g_cfg.volume + delta));
  M5Cardputer.Speaker.setVolume(g_cfg.volume);
  saveConfig();
}

bool handleGlobalShortcut(char c) {
  if (c == '[') {
    int prev = previousQueueIndex();
    if (prev >= 0) playQueueIndex(prev);
    return true;
  }
  if (c == ']') {
    int next = nextQueueIndex();
    if (next >= 0) playQueueIndex(next);
    return true;
  }
  if (c == '-') {
    applyVolumeChange(-10);
    return true;
  }
  if (c == '=') {
    applyVolumeChange(10);
    return true;
  }
  if (c == '0') {
    setScreensSleeping(!g_screensSleeping);
    return true;
  }
  return false;
}

char pollChar() {
  M5Cardputer.update();
  if (!g_screensSleeping) updateStatusPanel(false);
  if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) return 0;
  auto st = M5Cardputer.Keyboard.keysState();
  char c = 0;
  if (st.enter) c = '\r';
  else if (st.del) c = '\b';
  else if (st.fn) {
    if (M5Cardputer.Keyboard.isKeyPressed(';')) c = KUP;
    else if (M5Cardputer.Keyboard.isKeyPressed('.')) c = KDOWN;
    else if (M5Cardputer.Keyboard.isKeyPressed(',')) c = KLEFT;
    else if (M5Cardputer.Keyboard.isKeyPressed('/')) c = KRIGHT;
  }
  if (!c) {
    for (auto ch : st.word) {
      c = ((uint8_t)ch == 0x1b) ? KLEFT : ch;
      break;
    }
  }
  if (g_screensSleeping && c != '0') return 0;
  if (c && handleGlobalShortcut(c)) return 0;
  return c;
}

char waitChar() {
  while (true) {
    delay(20);
    char c = pollChar();
    if (c) return c;
  }
}

String textInput(const char* title, const char* prompt, const String& initial = "", bool hidden = false) {
  String value = initial;
  screenInit(title, "Enter=ok Bksp=del ,=voltar");
  AppDisplay.setTextSize(1);
  AppDisplay.setTextColor(C_DIM, C_BG);
  AppDisplay.setCursor(4, BODYY + 2);
  AppDisplay.print(prompt);

  auto redraw = [&]() {
    AppDisplay.fillRect(0, BODYY + 18, DW, LH + 4, C_BG);
    AppDisplay.setTextSize(2);
    AppDisplay.setTextColor(C_FG, C_BG);
    AppDisplay.setCursor(4, BODYY + 20);
    if (hidden && !g_cfg.showPasswords) {
      for (size_t i = 0; i < value.length(); ++i) AppDisplay.print('*');
    } else {
      AppDisplay.print(value);
    }
    AppDisplay.fillRect(AppDisplay.getCursorX(), BODYY + 20, 8, LH, C_TITFG);
  };

  redraw();
  while (true) {
    delay(10);
    M5Cardputer.update();
    updateStatusPanel(false);
    if (!M5Cardputer.Keyboard.isChange() || !M5Cardputer.Keyboard.isPressed()) continue;
    auto st = M5Cardputer.Keyboard.keysState();
    if (st.enter) return trimCopy(value);
    if (st.del) {
      if (value.length()) value.remove(value.length() - 1);
      redraw();
      continue;
    }
    for (auto ch : st.word) {
      if ((uint8_t)ch == 0x1b || ch == KLEFT) return trimCopy(value);
      value += ch;
    }
    redraw();
  }
}

bool confirmDialog(const char* title, const char* question, bool defaultYes = true) {
  int selected = defaultYes ? 0 : 1;
  auto draw = [&]() {
    screenInit(title, ";/./,/=muda Enter=ok");
    AppDisplay.setTextSize(2);
    AppDisplay.setTextColor(C_WARN, C_BG);
    AppDisplay.setCursor(4, BODYY + 2);
    AppDisplay.print(question);
    int y = BODYY + 30;
    AppDisplay.fillRoundRect(18, y, 90, LH + 4, 4, selected == 0 ? C_OK : C_DIM);
    AppDisplay.fillRoundRect(132, y, 90, LH + 4, 4, selected == 1 ? C_ERR : C_DIM);
    AppDisplay.setTextColor(C_FG, selected == 0 ? C_OK : C_DIM);
    AppDisplay.setCursor(48, y + 2);
    AppDisplay.print("SIM");
    AppDisplay.setTextColor(C_FG, selected == 1 ? C_ERR : C_DIM);
    AppDisplay.setCursor(168, y + 2);
    AppDisplay.print("NAO");
  };

  draw();
  while (true) {
    char c = waitChar();
    if (c == KUP || c == KDOWN || c == KLEFT || c == KRIGHT) {
      selected = 1 - selected;
      draw();
      continue;
    }
    if (c == '\r') return selected == 0;
  }
}

int visibleRows() {
  return BODYH / LH;
}

void drawMenuIcon(uint8_t icon, int x, int y, uint16_t color, uint16_t bg) {
  int cx = x + 9;
  int cy = y + 9;
  switch (icon) {
    case ICON_PLAY:
      AppDisplay.fillTriangle(x + 4, y + 3, x + 4, y + 15, x + 15, y + 9, color);
      break;
    case ICON_QUEUE:
      AppDisplay.fillRect(x + 2, y + 3, 3, 3, color);
      AppDisplay.fillRect(x + 2, y + 8, 3, 3, color);
      AppDisplay.fillRect(x + 2, y + 13, 3, 3, color);
      AppDisplay.drawFastHLine(x + 7, y + 4, 10, color);
      AppDisplay.drawFastHLine(x + 7, y + 9, 10, color);
      AppDisplay.drawFastHLine(x + 7, y + 14, 10, color);
      break;
    case ICON_ARTIST:
      AppDisplay.drawCircle(cx, y + 6, 3, color);
      AppDisplay.drawRoundRect(x + 4, y + 10, 10, 6, 3, color);
      break;
    case ICON_ALBUM:
      AppDisplay.drawRoundRect(x + 2, y + 2, 14, 14, 3, color);
      AppDisplay.drawCircle(cx, cy, 4, color);
      AppDisplay.fillCircle(cx, cy, 1, color);
      break;
    case ICON_PLAYLIST:
      AppDisplay.drawFastHLine(x + 2, y + 4, 8, color);
      AppDisplay.drawFastHLine(x + 2, y + 9, 8, color);
      AppDisplay.drawFastHLine(x + 2, y + 14, 8, color);
      AppDisplay.fillTriangle(x + 12, y + 3, x + 12, y + 15, x + 17, y + 9, color);
      break;
    case ICON_STAR:
      AppDisplay.fillTriangle(cx, y + 2, x + 11, y + 15, x + 2, y + 7, color);
      AppDisplay.fillTriangle(cx, y + 2, x + 16, y + 7, x + 7, y + 15, color);
      break;
    case ICON_SEARCH:
      AppDisplay.drawCircle(x + 8, y + 8, 5, color);
      AppDisplay.drawLine(x + 12, y + 12, x + 17, y + 17, color);
      break;
    case ICON_RANDOM:
      AppDisplay.drawLine(x + 2, y + 4, x + 8, y + 4, color);
      AppDisplay.drawLine(x + 8, y + 4, x + 16, y + 14, color);
      AppDisplay.drawLine(x + 2, y + 14, x + 8, y + 14, color);
      AppDisplay.drawLine(x + 8, y + 14, x + 11, y + 10, color);
      AppDisplay.drawLine(x + 16, y + 14, x + 13, y + 14, color);
      AppDisplay.drawLine(x + 16, y + 14, x + 16, y + 11, color);
      AppDisplay.drawLine(x + 16, y + 4, x + 13, y + 4, color);
      AppDisplay.drawLine(x + 16, y + 4, x + 16, y + 7, color);
      break;
    case ICON_WIFI:
      AppDisplay.fillCircle(cx, y + 14, 1, color);
      AppDisplay.drawArc(cx, y + 14, 5, 4, 225, 315, color);
      AppDisplay.drawArc(cx, y + 14, 9, 8, 225, 315, color);
      AppDisplay.drawArc(cx, y + 14, 13, 12, 225, 315, color);
      break;
    case ICON_SERVER:
      AppDisplay.drawRoundRect(x + 2, y + 3, 14, 5, 2, color);
      AppDisplay.drawRoundRect(x + 2, y + 10, 14, 5, 2, color);
      AppDisplay.fillCircle(x + 5, y + 5, 1, color);
      AppDisplay.fillCircle(x + 5, y + 12, 1, color);
      break;
    case ICON_REFRESH:
      AppDisplay.drawArc(cx, cy, 7, 6, 40, 320, color);
      AppDisplay.fillTriangle(x + 13, y + 3, x + 17, y + 5, x + 13, y + 7, color);
      break;
    case ICON_FOLDER:
      AppDisplay.drawRoundRect(x + 2, y + 5, 15, 10, 2, color);
      AppDisplay.drawFastHLine(x + 4, y + 3, 6, color);
      break;
    case ICON_NOTE:
      AppDisplay.drawRoundRect(x + 3, y + 2, 12, 14, 2, color);
      AppDisplay.drawFastHLine(x + 6, y + 6, 6, color);
      AppDisplay.drawFastHLine(x + 6, y + 10, 6, color);
      break;
    case ICON_SETTINGS:
      AppDisplay.drawCircle(cx, cy, 5, color);
      AppDisplay.drawCircle(cx, cy, 2, color);
      AppDisplay.drawFastHLine(cx - 8, cy, 3, color);
      AppDisplay.drawFastHLine(cx + 5, cy, 3, color);
      AppDisplay.drawFastVLine(cx, cy - 8, 3, color);
      AppDisplay.drawFastVLine(cx, cy + 5, 3, color);
      break;
    default:
      AppDisplay.fillCircle(cx, cy, 3, color);
      break;
  }
}

void drawMenuRows(const std::vector<MenuRow>& rows, int selected, int scroll, const char* title, const char* hint) {
  screenInit(title, hint);
  if (rows.empty()) {
    AppDisplay.setTextColor(C_DIM, C_BG);
    AppDisplay.setCursor(6, BODYY + 6);
    AppDisplay.print("(vazio)");
    return;
  }
  int rowsVisible = visibleRows();
  for (int i = 0; i < rowsVisible && (scroll + i) < (int)rows.size(); ++i) {
    int idx = scroll + i;
    int y = BODYY + i * LH;
    bool active = idx == selected;
    uint16_t bg = active ? C_SELBG : C_BG;
    uint16_t frame = active ? 0x6D7F : 0x2945;
    AppDisplay.fillRoundRect(2, y, DW - 4, LH - 1, 4, bg);
    AppDisplay.drawRoundRect(2, y, DW - 4, LH - 1, 4, frame);
    if (rows[idx].icon != ICON_NONE) {
      uint16_t iconColor = rows[idx].iconColor ? rows[idx].iconColor : (active ? C_SELFG : C_TITFG);
      drawMenuIcon(rows[idx].icon, 6, y, iconColor, bg);
    }
    AppDisplay.setTextSize(2);
    AppDisplay.setTextColor(active ? C_SELFG : C_FG, bg);
    int labelX = rows[idx].icon != ICON_NONE ? 28 : 8;
    AppDisplay.setCursor(labelX, y + 1);
    AppDisplay.print(ellipsize(rows[idx].label, rows[idx].sub.length() ? 19 : 23));
    if (rows[idx].sub.length()) {
      AppDisplay.setTextSize(1);
      AppDisplay.setTextColor(C_DIM, bg);
      int sw = rows[idx].sub.length() * 6;
      AppDisplay.setCursor(DW - sw - 3, y + 5);
      AppDisplay.print(rows[idx].sub);
    }
  }
}

int runMenu(const std::vector<MenuRow>& rows, const char* title, const char* hint, int start = 0) {
  int selected = rows.empty() ? -1 : std::max(0, std::min(start, (int)rows.size() - 1));
  int scroll = (selected >= visibleRows()) ? selected - visibleRows() + 1 : 0;
  drawMenuRows(rows, selected, scroll, title, hint);
  while (true) {
    delay(20);
    char c = pollChar();
    if (!c) continue;

    if (c == KUP && selected > 0) {
      --selected;
      if (selected < scroll) scroll = selected;
      drawMenuRows(rows, selected, scroll, title, hint);
    } else if (c == KDOWN && selected + 1 < (int)rows.size()) {
      ++selected;
      if (selected >= scroll + visibleRows()) scroll = selected - visibleRows() + 1;
      drawMenuRows(rows, selected, scroll, title, hint);
    } else if (c == '\r' || c == KRIGHT) {
      return selected;
    } else if (c == KLEFT) {
      return -1;
    }
  }
}

void saveConfig() {
  if (!g_sdOk) return;
  SD.remove(CFG_PATH);
  File f = SD.open(CFG_PATH, FILE_WRITE);
  if (!f) return;
  f.printf("wifi_ssid=%s\n", g_cfg.wifiSsid.c_str());
  f.printf("wifi_pass=%s\n", g_cfg.wifiPass.c_str());
  f.printf("base_url=%s\n", g_cfg.baseUrl.c_str());
  f.printf("username=%s\n", g_cfg.username.c_str());
  f.printf("password=%s\n", g_cfg.password.c_str());
  f.printf("stream_format=%s\n", g_cfg.streamFormat.c_str());
  f.printf("max_bitrate=%d\n", g_cfg.maxBitRate);
  f.printf("volume=%d\n", g_cfg.volume);
  f.printf("show_passwords=%d\n", g_cfg.showPasswords ? 1 : 0);
  f.close();
}

void loadConfig() {
  if (!g_sdOk) return;
  File f = SD.open(CFG_PATH);
  if (!f) return;
  while (f.available()) {
    String line = f.readStringUntil('\n');
    line.trim();
    if (!line.length() || line[0] == '#') continue;
    int eq = line.indexOf('=');
    if (eq < 0) continue;
    String key = trimCopy(line.substring(0, eq));
    String value = trimCopy(line.substring(eq + 1));
    if (key == "wifi_ssid") g_cfg.wifiSsid = value;
    else if (key == "wifi_pass") g_cfg.wifiPass = value;
    else if (key == "base_url") g_cfg.baseUrl = value;
    else if (key == "username") g_cfg.username = value;
    else if (key == "password") g_cfg.password = value;
    else if (key == "stream_format") g_cfg.streamFormat = value;
    else if (key == "max_bitrate") g_cfg.maxBitRate = std::max(64, (int)value.toInt());
    else if (key == "volume") g_cfg.volume = std::max(0, std::min(255, (int)value.toInt()));
    else if (key == "show_passwords") g_cfg.showPasswords = value.toInt() == 1;
  }
  f.close();
}

bool connectWiFi(bool interactive = true) {
  if (!g_cfg.wifiSsid.length()) {
    if (interactive) showMessage("WiFi", "SSID nao configurado", C_ERR);
    return false;
  }

  screenInit("WiFi", "Conectando...");
  AppDisplay.setCursor(4, BODYY);
  AppDisplay.printf("SSID: %s", g_cfg.wifiSsid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(200);
  WiFi.begin(g_cfg.wifiSsid.c_str(), g_cfg.wifiPass.c_str());
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i) {
    delay(250);
    AppDisplay.print('.');
    updateStatusPanel(true);
  }
  g_wifiOk = WiFi.status() == WL_CONNECTED;
  if (g_wifiOk) {
    g_cfg.wifiSsid = WiFi.SSID();
  }
  if (!g_wifiOk && interactive) showMessage("WiFi", "Falha ao conectar", C_ERR);
  return g_wifiOk;
}

bool connectSpecificWiFi(const String& ssid, const String& password, bool saveOnSuccess = true) {
  screenInit("WiFi", "Conectando...");
  AppDisplay.setCursor(4, BODYY);
  AppDisplay.printf("SSID: %s", ssid.c_str());
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(300);
  WiFi.begin(ssid.c_str(), password.c_str());
  for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; ++i) {
    delay(250);
    AppDisplay.print('.');
    updateStatusPanel(true);
  }
  g_wifiOk = WiFi.status() == WL_CONNECTED;
  if (!g_wifiOk) {
    showMessage("WiFi", "Falha ao conectar", C_ERR);
    return false;
  }
  g_cfg.wifiSsid = ssid;
  g_cfg.wifiPass = password;
  if (saveOnSuccess) saveConfig();
  showMessage("WiFi", "Conectado", C_OK);
  return true;
}

std::vector<WiFiNetworkItem> scanWiFiNetworks() {
  std::vector<WiFiNetworkItem> networks;
  screenInit("WiFi", "Escaneando...");
  AppDisplay.setCursor(4, BODYY);
  AppDisplay.print("Buscando redes...");
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(true);
  delay(400);
  int found = WiFi.scanNetworks(false, true);
  if (found > 0) networks.reserve(found);
  for (int i = 0; i < found; ++i) {
    WiFiNetworkItem item;
    item.ssid = WiFi.SSID(i);
    item.rssi = WiFi.RSSI(i);
    item.auth = WiFi.encryptionType(i);
    networks.push_back(item);
  }
  WiFi.scanDelete();
  std::sort(networks.begin(), networks.end(), [](const WiFiNetworkItem& a, const WiFiNetworkItem& b) {
    return a.rssi > b.rssi;
  });
  return networks;
}

void openWiFiScan() {
  std::vector<WiFiNetworkItem> networks = scanWiFiNetworks();
  if (networks.empty()) {
    showMessage("WiFi", "Nenhuma rede encontrada", C_WARN);
    return;
  }
  std::vector<MenuRow> rows;
  rows.reserve(networks.size());
  for (const auto& net : networks) {
    String sub = String(net.rssi) + "dBm ";
    sub += (net.auth == WIFI_AUTH_OPEN) ? "aberta" : "senha";
    rows.push_back({net.ssid, sub, ICON_WIFI, net.auth == WIFI_AUTH_OPEN ? C_OK : C_WARN});
  }
  int choice = runMenu(rows, "Redes WiFi", "Fn+;./, Enter escolhe");
  if (choice < 0) return;
  String password = "";
  if (networks[(size_t)choice].auth != WIFI_AUTH_OPEN) {
    password = textInput("WiFi", "Senha:", "", true);
  }
  connectSpecificWiFi(networks[(size_t)choice].ssid, password, true);
}

void showMessage(const char* title, const String& body, uint16_t color) {
  screenInit(title, "Enter ou , para sair");
  AppDisplay.setTextSize(2);
  AppDisplay.setTextColor(color, C_BG);
  AppDisplay.setCursor(4, BODYY);
  AppDisplay.print(body);
  while (true) {
    char c = waitChar();
    if (c == '\r' || c == KLEFT) return;
  }
}

void updateStatusPanel(bool force) {
  if (g_screensSleeping) return;
  if (!force && millis() - g_lastStatusRefresh < 400) return;
  g_lastStatusRefresh = millis();
  auto& d = M5Cardputer.Display;
  d.fillScreen(TFT_BLACK);
  d.setTextSize(1);
  d.setTextColor(TFT_CYAN, TFT_BLACK);
  d.setCursor(2, 2);
  d.print("Navidrome");
  d.setTextColor(g_wifiOk ? TFT_GREEN : TFT_RED, TFT_BLACK);
  d.setCursor(2, 14);
  if (g_wifiOk) {
    d.printf("%s %ddBm", WiFi.SSID().c_str(), WiFi.RSSI());
  } else {
    d.print("WiFi offline");
  }
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  d.setCursor(2, 26);
  if (g_playback.currentIndex >= 0 && g_playback.currentIndex < (int)g_playback.queue.size()) {
    const SongItem& song = g_playback.queue[g_playback.currentIndex];
    d.print(ellipsize(song.title, 18));
  } else {
    d.print("Nada tocando");
  }
  d.setCursor(2, 38);
  d.print(ellipsize(g_playback.status, 18));
  d.setCursor(2, 50);
  d.printf("Vol %d", g_cfg.volume);
}

bool apiGetJson(const String& endpoint, const String& extra, DynamicJsonDocument& doc, String& err) {
  if (!g_wifiOk && !connectWiFi(false)) {
    err = "WiFi offline";
    return false;
  }

  HTTPClient http;
  String url = apiUrl(endpoint, extra);
  if (!http.begin(url)) {
    err = "Nao abriu HTTP";
    return false;
  }
  http.useHTTP10(true);
  http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);
  http.setConnectTimeout(12000);
  http.setTimeout(20000);
  http.addHeader("Accept", "application/json");
  http.addHeader("Accept-Encoding", "identity");
  int code = http.GET();
  if (code <= 0) {
    err = "HTTP erro";
    http.end();
    return false;
  }
  if (code < 200 || code >= 300) {
    err = "HTTP " + String(code);
    http.end();
    return false;
  }

  String payload = http.getString();
  http.end();
  payload.trim();
  if (!payload.length()) {
    err = "Resposta vazia";
    return false;
  }
  if (payload.startsWith("<!DOCTYPE") || payload.startsWith("<html") || payload.startsWith("<HTML")) {
    err = "Servidor retornou HTML; revise URL base";
    return false;
  }

  DeserializationError jsonErr = deserializeJson(doc, payload);
  if (jsonErr) {
    if (jsonErr == DeserializationError::NoMemory) {
      err = "JSON grande demais";
    } else {
      err = "JSON invalido: " + String(jsonErr.c_str());
    }
    return false;
  }

  JsonObjectConst root = doc["subsonic-response"];
  const char* status = root["status"] | "";
  if (strcmp(status, "ok") != 0) {
    err = root["error"]["message"] | "Falha na API";
    return false;
  }
  return true;
}

SongItem songFromJson(JsonVariantConst v) {
  SongItem song;
  song.id = String(v["id"] | "");
  song.title = String(v["title"] | v["name"] | "Sem titulo");
  song.artist = String(v["artist"] | "");
  song.album = String(v["album"] | "");
  song.duration = v["duration"] | 0;
  song.starred = !v["starred"].isNull();
  return song;
}

AlbumItem albumFromJson(JsonVariantConst v) {
  AlbumItem album;
  album.id = String(v["id"] | "");
  album.name = String(v["name"] | "");
  album.artist = String(v["artist"] | "");
  album.year = v["year"] | 0;
  album.starred = !v["starred"].isNull();
  return album;
}

ArtistItem artistFromJson(JsonVariantConst v) {
  ArtistItem artist;
  artist.id = String(v["id"] | "");
  artist.name = String(v["name"] | "");
  artist.albumCount = v["albumCount"] | 0;
  return artist;
}

PlaylistItem playlistFromJson(JsonVariantConst v) {
  PlaylistItem item;
  item.id = String(v["id"] | "");
  item.name = String(v["name"] | "");
  item.songCount = v["songCount"] | 0;
  return item;
}

bool fetchArtists(std::vector<ArtistItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getArtists", "", doc, err)) return false;
  JsonObjectConst artists = doc["subsonic-response"]["artists"];
  addIfObjectOrArray(artists["index"], [&](JsonVariantConst idx) {
    addIfObjectOrArray(idx["artist"], [&](JsonVariantConst artistNode) {
      out.push_back(artistFromJson(artistNode));
    });
  });
  return true;
}

bool fetchArtistAlbums(const String& artistId, std::vector<AlbumItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getArtist", "id=" + urlEncode(artistId), doc, err)) return false;
  JsonObjectConst artist = doc["subsonic-response"]["artist"];
  addIfObjectOrArray(artist["album"], [&](JsonVariantConst albumNode) {
    out.push_back(albumFromJson(albumNode));
  });
  return true;
}

bool fetchAlbumTracks(const String& albumId, std::vector<SongItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getAlbum", "id=" + urlEncode(albumId), doc, err)) return false;
  JsonObjectConst album = doc["subsonic-response"]["album"];
  addIfObjectOrArray(album["song"], [&](JsonVariantConst songNode) {
    out.push_back(songFromJson(songNode));
  });
  return true;
}

bool fetchAlbumList(const String& type, int size, int offset, std::vector<AlbumItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  String extra = "type=" + urlEncode(type) + "&size=" + String(size) + "&offset=" + String(offset);
  if (!apiGetJson("getAlbumList2", extra, doc, err)) return false;
  JsonObjectConst albums = doc["subsonic-response"]["albumList2"];
  addIfObjectOrArray(albums["album"], [&](JsonVariantConst albumNode) {
    out.push_back(albumFromJson(albumNode));
  });
  return true;
}

bool fetchRandomSongs(int size, std::vector<SongItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getRandomSongs", "size=" + String(size), doc, err)) return false;
  JsonObjectConst songs = doc["subsonic-response"]["randomSongs"];
  addIfObjectOrArray(songs["song"], [&](JsonVariantConst songNode) {
    out.push_back(songFromJson(songNode));
  });
  return true;
}

bool fetchStarredSongs(std::vector<SongItem>& songs, std::vector<AlbumItem>& albums, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getStarred2", "", doc, err)) return false;
  JsonObjectConst root = doc["subsonic-response"]["starred2"];
  addIfObjectOrArray(root["song"], [&](JsonVariantConst songNode) {
    songs.push_back(songFromJson(songNode));
  });
  addIfObjectOrArray(root["album"], [&](JsonVariantConst albumNode) {
    albums.push_back(albumFromJson(albumNode));
  });
  return true;
}

bool fetchPlaylists(std::vector<PlaylistItem>& out, String& err) {
  DynamicJsonDocument doc(32768);
  if (!apiGetJson("getPlaylists", "", doc, err)) return false;
  JsonObjectConst root = doc["subsonic-response"]["playlists"];
  addIfObjectOrArray(root["playlist"], [&](JsonVariantConst playlistNode) {
    out.push_back(playlistFromJson(playlistNode));
  });
  return true;
}

bool fetchPlaylistSongs(const String& playlistId, std::vector<SongItem>& out, String& err) {
  DynamicJsonDocument doc(65536);
  if (!apiGetJson("getPlaylist", "id=" + urlEncode(playlistId), doc, err)) return false;
  JsonObjectConst root = doc["subsonic-response"]["playlist"];
  addIfObjectOrArray(root["entry"], [&](JsonVariantConst songNode) {
    out.push_back(songFromJson(songNode));
  });
  return true;
}

bool searchNavidrome(const String& query, SearchResults& out, String& err) {
  DynamicJsonDocument doc(131072);
  String extra = "query=" + urlEncode(query) + "&artistCount=25&albumCount=25&songCount=50";
  if (!apiGetJson("search3", extra, doc, err)) return false;
  JsonObjectConst root = doc["subsonic-response"]["searchResult3"];
  addIfObjectOrArray(root["artist"], [&](JsonVariantConst item) { out.artists.push_back(artistFromJson(item)); });
  addIfObjectOrArray(root["album"], [&](JsonVariantConst item) { out.albums.push_back(albumFromJson(item)); });
  addIfObjectOrArray(root["song"], [&](JsonVariantConst item) { out.songs.push_back(songFromJson(item)); });
  return true;
}

bool setSongStarred(const SongItem& song, bool starred, String& err) {
  DynamicJsonDocument doc(8192);
  String endpoint = starred ? "star" : "unstar";
  return apiGetJson(endpoint, "id=" + urlEncode(song.id), doc, err);
}

void stopDecoder() {
  if (g_decoder) {
    g_decoder->stop();
    delete g_decoder;
    g_decoder = nullptr;
  }
  if (g_streamBuffer) {
    g_streamBuffer->close();
    delete g_streamBuffer;
    g_streamBuffer = nullptr;
  }
  if (g_stream) {
    g_stream->close();
    delete g_stream;
    g_stream = nullptr;
  }
  g_audioOut.stop();
}

void startTrackByIndex(int index) {
  if (index < 0 || index >= (int)g_playback.queue.size()) return;
  stopDecoder();
  const SongItem& song = g_playback.queue[index];
  g_stream = new AudioFileSourceHTTPStream(streamUrl(song).c_str());
  g_streamBuffer = new AudioFileSourceBuffer(g_stream, g_preallocBuffer, PREALLOCATE_BUFFER_SIZE);
  g_decoder = new AudioGeneratorMP3(g_preallocCodec, PREALLOCATE_CODEC_SIZE);
  g_decoder->begin(g_streamBuffer, &g_audioOut);
  g_playback.currentIndex = index;
  g_playback.paused = false;
  g_playback.status = "Tocando: " + ellipsize(song.title, 18);
  g_decoderStoppedNaturally = false;
}

void queueReplaceAndPlay(const std::vector<SongItem>& songs, int startIndex = 0) {
  g_playback.queue = songs;
  if (g_playback.queue.empty()) {
    g_playback.currentIndex = -1;
    g_playback.status = "Fila vazia";
    stopDecoder();
    return;
  }
  playQueueIndex(startIndex);
}

void queueAppend(const std::vector<SongItem>& songs) {
  g_playback.queue.insert(g_playback.queue.end(), songs.begin(), songs.end());
  if (g_playback.currentIndex < 0 && !g_playback.queue.empty()) playQueueIndex(0);
}

void playQueueIndex(int index) {
  if (index < 0 || index >= (int)g_playback.queue.size()) return;
  g_requestedTrackIndex = index;
}

int nextQueueIndex() {
  if (g_playback.queue.empty()) return -1;
  if (g_playback.repeatOne && g_playback.currentIndex >= 0) return g_playback.currentIndex;
  if (g_playback.shuffle && g_playback.queue.size() > 1) {
    int next = g_playback.currentIndex;
    while (next == g_playback.currentIndex) next = esp_random() % g_playback.queue.size();
    return next;
  }
  int next = g_playback.currentIndex + 1;
  if (next >= (int)g_playback.queue.size()) {
    if (g_playback.repeatAll) return 0;
    return -1;
  }
  return next;
}

int previousQueueIndex() {
  if (g_playback.queue.empty()) return -1;
  int prev = g_playback.currentIndex - 1;
  if (prev < 0) prev = g_playback.repeatAll ? (int)g_playback.queue.size() - 1 : 0;
  return prev;
}

void decodeTask(void*) {
  for (;;) {
    delay(1);
    if (g_requestedTrackIndex >= -1) {
      int requested = g_requestedTrackIndex;
      g_requestedTrackIndex = -2;
      if (requested == -1) {
        stopDecoder();
        g_playback.currentIndex = -1;
        g_playback.status = "Parado";
      } else {
        startTrackByIndex(requested);
      }
    }

    if (g_decoder && g_decoder->isRunning()) {
      if (!g_decoder->loop()) {
        g_decoder->stop();
        g_decoderStoppedNaturally = true;
      }
      continue;
    }

    if (g_decoderStoppedNaturally) {
      g_decoderStoppedNaturally = false;
      int next = nextQueueIndex();
      if (next >= 0) {
        startTrackByIndex(next);
      } else {
        stopDecoder();
        g_playback.status = "Fila concluida";
      }
    }
  }
}

std::vector<MenuRow> songsToRows(const std::vector<SongItem>& songs) {
  std::vector<MenuRow> rows;
  rows.reserve(songs.size());
  for (const SongItem& song : songs) {
    MenuRow row;
    row.label = safeText(song.title, "Sem titulo");
    row.sub = ellipsize(song.artist.length() ? song.artist : song.album, 15);
    rows.push_back(row);
  }
  return rows;
}

std::vector<MenuRow> albumsToRows(const std::vector<AlbumItem>& albums) {
  std::vector<MenuRow> rows;
  rows.reserve(albums.size());
  for (const AlbumItem& album : albums) {
    MenuRow row;
    row.label = safeText(album.name, "Album");
    row.sub = album.artist;
    rows.push_back(row);
  }
  return rows;
}

std::vector<MenuRow> artistsToRows(const std::vector<ArtistItem>& artists) {
  std::vector<MenuRow> rows;
  rows.reserve(artists.size());
  for (const ArtistItem& artist : artists) {
    MenuRow row;
    row.label = safeText(artist.name, "Artista");
    row.sub = artist.albumCount ? String(artist.albumCount) + " alb" : "";
    rows.push_back(row);
  }
  return rows;
}

std::vector<MenuRow> playlistsToRows(const std::vector<PlaylistItem>& playlists) {
  std::vector<MenuRow> rows;
  rows.reserve(playlists.size());
  for (const PlaylistItem& item : playlists) {
    MenuRow row;
    row.label = safeText(item.name, "Playlist");
    row.sub = String(item.songCount) + " faixas";
    rows.push_back(row);
  }
  return rows;
}

void actOnSongs(const std::vector<SongItem>& songs, int chosenIndex, const char* sourceTitle) {
  if (songs.empty() || chosenIndex < 0 || chosenIndex >= (int)songs.size()) return;
  const char* options[] = {"Tocar daqui", "Adicionar faixa", "Adicionar album/lista", "Cancelar"};
  std::vector<MenuRow> rows;
  for (const char* option : options) rows.push_back({option, ""});
  int action = runMenu(rows, sourceTitle, ";/. move Enter ok , volta");
  if (action == 0) {
    queueReplaceAndPlay(songs, chosenIndex);
  } else if (action == 1) {
    queueAppend({songs[(size_t)chosenIndex]});
  } else if (action == 2) {
    queueAppend(songs);
  }
}

void browseAlbumSongs(const AlbumItem& album) {
  String err;
  std::vector<SongItem> songs;
  screenInit("Album", "Carregando...");
  if (!fetchAlbumTracks(album.id, songs, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int pick = runMenu(songsToRows(songs), album.name.c_str(), ";/. move Enter ok , volta");
  if (pick >= 0) actOnSongs(songs, pick, "Faixas");
}

void browseArtists() {
  String err;
  std::vector<ArtistItem> artists;
  screenInit("Artistas", "Carregando...");
  if (!fetchArtists(artists, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int artistIndex = runMenu(artistsToRows(artists), "Artistas", ";/. move Enter ok , volta");
  if (artistIndex < 0) return;

  std::vector<AlbumItem> albums;
  screenInit("Albuns", "Carregando...");
  if (!fetchArtistAlbums(artists[(size_t)artistIndex].id, albums, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int albumIndex = runMenu(albumsToRows(albums), artists[(size_t)artistIndex].name.c_str(), ";/. move Enter ok , volta");
  if (albumIndex >= 0) browseAlbumSongs(albums[(size_t)albumIndex]);
}

void browseAlbums() {
  std::vector<MenuRow> kinds = {
      {"Recentes", "newest"},
      {"Alfabetico", "alphabeticalByName"},
      {"Mais tocados", "frequent"},
      {"Mais recentes", "recent"},
      {"Aleatorios", "random"},
  };
  int kind = runMenu(kinds, "Albuns", ";/. move Enter ok , volta");
  if (kind < 0) return;
  String err;
  std::vector<AlbumItem> albums;
  screenInit("Albuns", "Carregando...");
  if (!fetchAlbumList(kinds[(size_t)kind].sub, 80, 0, albums, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int albumIndex = runMenu(albumsToRows(albums), "Albuns", ";/. move Enter ok , volta");
  if (albumIndex >= 0) browseAlbumSongs(albums[(size_t)albumIndex]);
}

void browsePlaylists() {
  String err;
  std::vector<PlaylistItem> playlists;
  screenInit("Playlists", "Carregando...");
  if (!fetchPlaylists(playlists, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int playlistIndex = runMenu(playlistsToRows(playlists), "Playlists", ";/. move Enter ok , volta");
  if (playlistIndex < 0) return;
  std::vector<SongItem> songs;
  screenInit("Playlist", "Carregando...");
  if (!fetchPlaylistSongs(playlists[(size_t)playlistIndex].id, songs, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int songIndex = runMenu(songsToRows(songs), playlists[(size_t)playlistIndex].name.c_str(), ";/. move Enter ok , volta");
  if (songIndex >= 0) actOnSongs(songs, songIndex, "Playlist");
}

void browseStarred() {
  String err;
  std::vector<SongItem> songs;
  std::vector<AlbumItem> albums;
  screenInit("Favoritos", "Carregando...");
  if (!fetchStarredSongs(songs, albums, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }

  std::vector<MenuRow> root = {
      {"Faixas favoritas", String(songs.size())},
      {"Albuns favoritos", String(albums.size())},
  };
  int section = runMenu(root, "Favoritos", ";/. move Enter ok , volta");
  if (section == 0) {
    int idx = runMenu(songsToRows(songs), "Faixas", ";/. move Enter ok , volta");
    if (idx >= 0) actOnSongs(songs, idx, "Faixas");
  } else if (section == 1) {
    int idx = runMenu(albumsToRows(albums), "Albuns", ";/. move Enter ok , volta");
    if (idx >= 0) browseAlbumSongs(albums[(size_t)idx]);
  }
}

void browseRandom() {
  String err;
  std::vector<SongItem> songs;
  screenInit("Aleatorio", "Carregando...");
  if (!fetchRandomSongs(40, songs, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }
  int idx = runMenu(songsToRows(songs), "Aleatorio", ";/. move Enter ok , volta");
  if (idx >= 0) actOnSongs(songs, idx, "Aleatorio");
}

void openSearch() {
  String query = textInput("Busca", "Termo:", "");
  if (!query.length()) return;
  String err;
  SearchResults results;
  screenInit("Busca", "Carregando...");
  if (!searchNavidrome(query, results, err)) {
    showMessage("Erro", err, C_ERR);
    return;
  }

  std::vector<MenuRow> sections = {
      {"Artistas", String(results.artists.size())},
      {"Albuns", String(results.albums.size())},
      {"Faixas", String(results.songs.size())},
  };
  int section = runMenu(sections, "Resultados", ";/. move Enter ok , volta");
  if (section == 0) {
    int idx = runMenu(artistsToRows(results.artists), "Artistas", ";/. move Enter ok , volta");
    if (idx >= 0) {
      std::vector<AlbumItem> albums;
      if (fetchArtistAlbums(results.artists[(size_t)idx].id, albums, err)) {
        int albumIdx = runMenu(albumsToRows(albums), results.artists[(size_t)idx].name.c_str(), ";/. move Enter ok , volta");
        if (albumIdx >= 0) browseAlbumSongs(albums[(size_t)albumIdx]);
      }
    }
  } else if (section == 1) {
    int idx = runMenu(albumsToRows(results.albums), "Albuns", ";/. move Enter ok , volta");
    if (idx >= 0) browseAlbumSongs(results.albums[(size_t)idx]);
  } else if (section == 2) {
    int idx = runMenu(songsToRows(results.songs), "Faixas", ";/. move Enter ok , volta");
    if (idx >= 0) actOnSongs(results.songs, idx, "Busca");
  }
}

void openQueue() {
  while (true) {
    if (g_playback.queue.empty()) {
      showMessage("Fila", "Fila vazia", C_DIM);
      return;
    }
    auto rows = songsToRows(g_playback.queue);
    int idx = runMenu(rows, "Fila", ";/. move Enter ok , volta", std::max(g_playback.currentIndex, 0));
    if (idx < 0) return;
    std::vector<MenuRow> actions = {
        {"Tocar item", ""},
        {"Remover item", ""},
        {"Limpar fila", ""},
    };
    int action = runMenu(actions, "Fila", ";/. move Enter ok , volta");
    if (action == 0) {
      playQueueIndex(idx);
      return;
    }
    if (action == 1) {
      g_playback.queue.erase(g_playback.queue.begin() + idx);
      if (g_playback.queue.empty()) {
        g_requestedTrackIndex = -1;
        return;
      }
      if (idx < g_playback.currentIndex) --g_playback.currentIndex;
      if (idx == g_playback.currentIndex) {
        int next = std::min(idx, (int)g_playback.queue.size() - 1);
        playQueueIndex(next);
      }
    }
    if (action == 2 && confirmDialog("Fila", "Limpar fila?", false)) {
      g_playback.queue.clear();
      g_requestedTrackIndex = -1;
      return;
    }
  }
}

void openNowPlaying() {
  int lastIndex = -99;
  int lastVolume = -1;
  bool lastShuffle = false;
  bool lastRepeatAll = true;
  bool lastRepeatOne = false;
  bool lastStarred = false;
  bool baseDrawn = false;
  unsigned long lastDraw = 0;
  while (true) {
    bool trackChanged = lastIndex != g_playback.currentIndex;
    bool infoChanged = trackChanged || lastVolume != g_cfg.volume || lastShuffle != g_playback.shuffle ||
                       lastRepeatAll != g_playback.repeatAll || lastRepeatOne != g_playback.repeatOne ||
                       (g_playback.currentIndex >= 0 && g_playback.currentIndex < (int)g_playback.queue.size() &&
                        lastStarred != g_playback.queue[g_playback.currentIndex].starred);

    if (!baseDrawn || infoChanged) {
      screenInit("Tocando", "[ ] faixa  -/+ vol  0 tela");
      AppDisplay.setTextSize(2);
      AppDisplay.setTextColor(C_FG, C_BG);
      AppDisplay.setCursor(4, BODYY);
      if (g_playback.currentIndex >= 0 && g_playback.currentIndex < (int)g_playback.queue.size()) {
        const SongItem& song = g_playback.queue[g_playback.currentIndex];
        AppDisplay.print(ellipsize(song.title, 24));
        AppDisplay.setTextSize(1);
        AppDisplay.setTextColor(C_DIM, C_BG);
        AppDisplay.setCursor(4, BODYY + 22);
        AppDisplay.print(ellipsize(song.artist, 40));
        AppDisplay.setCursor(4, BODYY + 34);
        AppDisplay.print(ellipsize(song.album, 40));
        AppDisplay.setCursor(4, BODYY + 50);
        AppDisplay.printf("Fila %d/%d", g_playback.currentIndex + 1, (int)g_playback.queue.size());
        AppDisplay.setCursor(4, BODYY + 62);
        AppDisplay.printf("Vol %d  %s  %s",
                          g_cfg.volume,
                          g_playback.shuffle ? "Shuffle" : "Ordem",
                          g_playback.repeatOne ? "Rpt1" : (g_playback.repeatAll ? "RptAll" : "RptOff"));
        AppDisplay.setCursor(4, BODYY + 74);
        AppDisplay.print(song.starred ? "Favorita" : "Nao favorita");
      } else {
        AppDisplay.print("Nada tocando");
      }
      int barsX = 10;
      int barsY = BODYY + 92;
      int barsW = DW - 20;
      int barsH = 92;
      AppDisplay.drawRoundRect(barsX, barsY, barsW, barsH, 6, 0x2945);
      baseDrawn = true;
    }

    if (millis() - lastDraw >= 80) {
      int barsX = 10;
      int barsY = BODYY + 92;
      int barsW = DW - 20;
      int barsH = 92;
      AppDisplay.fillRect(barsX + 1, barsY + 1, barsW - 2, barsH - 2, C_BG);
      AppDisplay.drawRoundRect(barsX, barsY, barsW, barsH, 6, 0x2945);
      if (g_playback.currentIndex >= 0 && g_playback.currentIndex < (int)g_playback.queue.size()) {
        int count = 18;
        int gap = 3;
        int barWidth = (barsW - 16 - ((count - 1) * gap)) / count;
        unsigned long tick = millis() / 70;
        for (int i = 0; i < count; ++i) {
          float wave = sinf((tick + (i * 4) + (g_playback.currentIndex * 3)) * 0.35f);
          int h = 10 + (int)((wave + 1.0f) * 28.0f);
          uint16_t color = (i % 3 == 0) ? 0x07FFu : ((i % 3 == 1) ? 0xFFE0u : 0x07E0u);
          int x = barsX + 8 + i * (barWidth + gap);
          int y = barsY + barsH - 8 - h;
          AppDisplay.fillRoundRect(x, y, barWidth, h, 2, color);
        }
      }

      lastIndex = g_playback.currentIndex;
      lastVolume = g_cfg.volume;
      lastShuffle = g_playback.shuffle;
      lastRepeatAll = g_playback.repeatAll;
      lastRepeatOne = g_playback.repeatOne;
      if (g_playback.currentIndex >= 0 && g_playback.currentIndex < (int)g_playback.queue.size()) {
        lastStarred = g_playback.queue[g_playback.currentIndex].starred;
      }
      lastDraw = millis();
    }

    delay(10);
    char c = pollChar();
    if (!c) continue;
    if (c == KLEFT) return;
    if (c == KUP) {
      int prev = previousQueueIndex();
      if (prev >= 0) playQueueIndex(prev);
    } else if (c == KDOWN) {
      int next = nextQueueIndex();
      if (next >= 0) playQueueIndex(next);
    } else if (c == KRIGHT || c == '\r') {
      if (g_playback.currentIndex >= 0) playQueueIndex(g_playback.currentIndex);
    } else if (c == 'r' || c == 'R') {
      if (g_playback.repeatAll && !g_playback.repeatOne) {
        g_playback.repeatOne = true;
      } else if (g_playback.repeatOne) {
        g_playback.repeatOne = false;
        g_playback.repeatAll = false;
      } else {
        g_playback.repeatAll = true;
      }
    } else if ((c == 's' || c == 'S')) {
      g_playback.shuffle = !g_playback.shuffle;
    } else if ((c == 'f' || c == 'F') && g_playback.currentIndex >= 0) {
      SongItem& song = g_playback.queue[g_playback.currentIndex];
      String err;
      bool newState = !song.starred;
      if (setSongStarred(song, newState, err)) {
        song.starred = newState;
        g_playback.status = newState ? "Favorita marcada" : "Favorita removida";
      } else {
        g_playback.status = err;
      }
    }
  }
}

void openWiFiConfig() {
  while (true) {
    std::vector<MenuRow> rows = {
        {"Escanear redes", "", ICON_SEARCH, C_TITFG},
        {"SSID manual", g_cfg.wifiSsid.length() ? g_cfg.wifiSsid : "nao salvo", ICON_NOTE, C_FG},
        {"Conectar salvo", g_cfg.wifiSsid.length() ? g_cfg.wifiSsid : "sem rede", ICON_WIFI, C_OK},
        {"Desconectar", g_wifiOk ? "ativo" : "off", ICON_REFRESH, C_WARN},
        {"Voltar", "", ICON_FOLDER, C_DIM},
    };
    int choice = runMenu(rows, "WiFi", "Fn+;./, Enter escolhe");
    if (choice < 0 || choice == 4) return;
    if (choice == 0) {
      openWiFiScan();
    } else if (choice == 1) {
      g_cfg.wifiSsid = textInput("WiFi", "SSID:", g_cfg.wifiSsid);
      g_cfg.wifiPass = textInput("WiFi", "Senha:", g_cfg.wifiPass, true);
      saveConfig();
      connectWiFi(true);
    } else if (choice == 2) {
      connectWiFi(true);
    } else if (choice == 3) {
      WiFi.disconnect(true);
      g_wifiOk = false;
      showMessage("WiFi", "Desconectado", C_DIM);
    }
  }
}

void openServerConfig() {
  g_cfg.baseUrl = textInput("Servidor", "URL base:", g_cfg.baseUrl);
  g_cfg.username = textInput("Servidor", "Usuario:", g_cfg.username);
  g_cfg.password = textInput("Servidor", "Senha:", g_cfg.password, true);
  g_cfg.maxBitRate = std::max(64, (int)textInput("Servidor", "Bitrate mp3:", String(g_cfg.maxBitRate)).toInt());
  g_cfg.volume = std::max(0, std::min(255, (int)textInput("Servidor", "Volume 0-255:", String(g_cfg.volume)).toInt()));
  M5Cardputer.Speaker.setVolume(g_cfg.volume);
  saveConfig();
}

void openSettings() {
  while (true) {
    std::vector<MenuRow> rows = {
        {"Mostrar senhas", g_cfg.showPasswords ? "visivel" : "oculta", ICON_NOTE, g_cfg.showPasswords ? C_OK : C_WARN},
        {"Volume", String(g_cfg.volume), ICON_PLAY, C_TITFG},
        {"Bitrate MP3", String(g_cfg.maxBitRate), ICON_SERVER, C_TITFG},
        {"Bluetooth audio", "indisponivel no S3", ICON_WIFI, C_WARN},
        {"Voltar", "", ICON_FOLDER, C_DIM},
    };
    int choice = runMenu(rows, "Configuracoes", "Fn+;./, Enter escolhe");
    if (choice < 0 || choice == 4) return;
    if (choice == 0) {
      g_cfg.showPasswords = !g_cfg.showPasswords;
      saveConfig();
    } else if (choice == 1) {
      g_cfg.volume = std::max(0, std::min(255, (int)textInput("Config", "Volume 0-255:", String(g_cfg.volume)).toInt()));
      M5Cardputer.Speaker.setVolume(g_cfg.volume);
      saveConfig();
    } else if (choice == 2) {
      g_cfg.maxBitRate = std::max(64, (int)textInput("Config", "Bitrate mp3:", String(g_cfg.maxBitRate)).toInt());
      saveConfig();
    } else if (choice == 3) {
      showMessage("Bluetooth", "ESP32-S3 sem A2DP para fone", C_WARN);
    }
  }
}

void mainMenu() {
  while (true) {
    std::vector<MenuRow> rows = {
        {"Tocando agora", g_playback.currentIndex >= 0 ? "ativo" : "parado", ICON_PLAY, C_OK},
        {"Fila", String(g_playback.queue.size()) + " itens", ICON_QUEUE, C_TITFG},
        {"Artistas", "", ICON_ARTIST, 0xFD20u},
        {"Albuns", "", ICON_ALBUM, 0xFFE0u},
        {"Playlists", "", ICON_PLAYLIST, 0xD69Au},
        {"Favoritos", "", ICON_STAR, C_WARN},
        {"Busca", "", ICON_SEARCH, C_TITFG},
        {"Aleatorio", "", ICON_RANDOM, 0x7FFu},
        {"WiFi", g_wifiOk ? "ok" : "off", ICON_WIFI, g_wifiOk ? C_OK : C_ERR},
        {"Servidor", isConfigured() ? g_cfg.username : "configurar", ICON_SERVER, 0xAFE5u},
        {"Configuracoes", "", ICON_SETTINGS, C_TITFG},
        {"Reconectar", "", ICON_REFRESH, C_DIM},
    };
    int choice = runMenu(rows, "Navidrome", "Fn+;./, ou ;./, Enter");
    switch (choice) {
      case 0: openNowPlaying(); break;
      case 1: openQueue(); break;
      case 2: browseArtists(); break;
      case 3: browseAlbums(); break;
      case 4: browsePlaylists(); break;
      case 5: browseStarred(); break;
      case 6: openSearch(); break;
      case 7: browseRandom(); break;
      case 8: openWiFiConfig(); break;
      case 9: openServerConfig(); break;
      case 10: openSettings(); break;
      case 11:
        connectWiFi(true);
        break;
      default:
        break;
    }
  }
}

void setup() {
  auto cfg = M5.config();
  M5Cardputer.begin(cfg, true);
  M5Cardputer.Display.setRotation(1);
  M5Cardputer.Display.setBrightness(96);
  M5Cardputer.Display.fillScreen(TFT_BLACK);

  sdSPI.begin(EXT_LCD_SCK, EXT_LCD_MISO, EXT_LCD_MOSI, EXT_SD_CS);
  digitalWrite(EXT_SD_CS, HIGH);
  if (!AppDisplay.init()) while (true) delay(1000);
  AppDisplay.setRotation(3);
  AppDisplay.setColorDepth(16);
  AppDisplay.fillScreen(C_BG);
  AppDisplay.setBrightness(128);
  Serial.begin(115200);

  AppDisplay.setTextSize(2);
  AppDisplay.setTextColor(C_TITFG, C_BG);
  AppDisplay.setCursor(48, 84);
  AppDisplay.print("Navidrome Player");
  AppDisplay.setTextSize(1);
  AppDisplay.setTextColor(C_DIM, C_BG);
  AppDisplay.setCursor(84, 110);
  AppDisplay.print("Cardputer-Adv");
  delay(500);

  lcdQuiesce();
  g_sdOk = SD.begin(EXT_SD_CS, sdSPI, 40000000, "/sd", 5, false);
  digitalWrite(EXT_SD_CS, HIGH);
  if (g_sdOk) {
    if (!SD.exists(APP_DIR)) SD.mkdir(APP_DIR);
    loadConfig();
  }

  auto spkCfg = M5Cardputer.Speaker.config();
  spkCfg.sample_rate = 48000;
  spkCfg.task_pinned_core = APP_CPU_NUM;
  M5Cardputer.Speaker.config(spkCfg);
  M5Cardputer.Speaker.begin();
  M5Cardputer.Speaker.setVolume(g_cfg.volume);

  g_preallocBuffer = malloc(PREALLOCATE_BUFFER_SIZE);
  g_preallocCodec = malloc(PREALLOCATE_CODEC_SIZE);

  updateStatusPanel(true);
  if (g_cfg.wifiSsid.length()) connectWiFi(false);

  xTaskCreatePinnedToCore(decodeTask, "decodeTask", 8192, nullptr, 1, nullptr, PRO_CPU_NUM);
}

void loop() {
  if (!g_sdOk) {
    showMessage("SD", "Falha ao montar SD", C_ERR);
    delay(1000);
    return;
  }

  mainMenu();
}
