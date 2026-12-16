#include "webcfg.h"
#include "config.h"

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include <DNSServer.h>

static ESP8266WebServer srv(80);
static DNSServer        dns;
static bool             s_active = false;
static bool             s_routesBound = false;

/* ==================== 小工具 ==================== */

static String esc(const char* s) {
  String o;
  if (!s) return o;
  o.reserve(strlen(s) + 8);
  for (const char* p = s; *p; p++) {
    switch (*p) {
      case '&':  o += F("&amp;");  break;
      case '<':  o += F("&lt;");   break;
      case '>':  o += F("&gt;");   break;
      case '"':  o += F("&quot;"); break;
      case '\'': o += F("&#39;");  break;
      default:   o += *p;          break;
    }
  }
  return o;
}

/* ==================== 串口回显（配网调试用） ==================== */
/* 配网时没有桥流量，借数据口当调试口：把浏览器提交的每个字段原样打印出来。
   正式版必须是 false —— 否则接上主机后这些字节会直接灌给对面芯片。 */
static const bool CFG_ECHO = false;

static void echoKV(const char* k, const String& v) {
  if (!CFG_ECHO) return;
  Serial.print(F("[CFG] "));
  Serial.print(k);
  Serial.print(F("='"));
  Serial.print(v);
  Serial.print(F("' len="));
  Serial.println((unsigned)v.length());
}

static void echoLine(const String& s) {
  if (!CFG_ECHO) return;
  Serial.print(F("[CFG] "));
  Serial.println(s);
}

void cfgEchoAll(const char* tag) {
  if (!CFG_ECHO) return;
  Serial.println();
  echoLine(String(F("---- ")) + tag + F(" ----"));
  echoKV("ssid",   String(cfg.ssid));
  echoKV("pass",   String(cfg.pass));
  echoKV("host",   String(cfg.host));
  echoKV("port",   String((unsigned)cfg.port));
  echoKV("user",   String(cfg.user));
  echoKV("mpass",  String(cfg.mpass));
  echoKV("devid",  String(cfg.devid));
  echoKV("prefix", String(cfg.prefix));
  echoKV("baud",   String((unsigned long)cfg.baud));
  echoLine(String(F("wifi_empty=")) + (cfgWifiEmpty() ? F("1(会开热点)") : F("0(会连 WiFi)")));
}

static void setStr(char* dst, size_t cap, const String& v) {
  memset(dst, 0, cap);
  if (v.length() == 0) return;
  strncpy(dst, v.c_str(), cap - 1);
}

static String pageErr(const String& why) {
  String p;
  p += F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<style>body{font-family:-apple-system,'Microsoft YaHei',sans-serif;max-width:430px;"
         "margin:0 auto;padding:24px;background:#f4f5f7;color:#222}"
         "h3{color:#d9534f}a{display:inline-block;margin-top:18px;color:#2b7de9}</style></head><body>");
  p += F("<h3>保存失败</h3><p>");
  p += why;
  p += F("</p><a href='/'>返回修改</a></body></html>");
  return p;
}

static String pageDone(const String& title, const String& sub) {
  String p;
  p += F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<style>body{font-family:-apple-system,'Microsoft YaHei',sans-serif;max-width:430px;"
         "margin:0 auto;padding:24px;background:#f4f5f7;color:#222;text-align:center}"
         "h3{margin-top:40px}</style></head><body><h3>");
  p += title;
  p += F("</h3><p>");
  p += sub;
  p += F("</p></body></html>");
  return p;
}

/* ==================== 附近 WiFi 列表 ==================== */

/* ==================== 附近网络 ==================== */
/* 去重（同名只留最强）+ 按信号强弱排序。原来不去重不排序，同名网络会在列表里
   出现好几行，手机上极易点错；<select> 又没有默认选中项，浏览器会自己落到
   第一行（往往是隔壁的信号最强的那个），导致"我明明选了这个，存进去却是别的"。 */

struct NetEntry {
  String  ssid;
  int32_t rssi;
};

static NetEntry g_scan[40];
static int      g_scanCnt = 0;
static bool     g_scanned = false;

static void scanOnce() {
  if (g_scanned) return;
  g_scanned = true;
  g_scanCnt = 0;
  int n = WiFi.scanNetworks(false, true);   /* 同步扫，AP 模式下 2~4 秒 */
  for (int i = 0; i < n && g_scanCnt < 40; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    int32_t r = WiFi.RSSI(i);
    bool dup = false;
    for (int j = 0; j < g_scanCnt; j++) {
      if (g_scan[j].ssid == s) { if (r > g_scan[j].rssi) g_scan[j].rssi = r; dup = true; break; }
    }
    if (dup) continue;
    g_scan[g_scanCnt].ssid = s;
    g_scan[g_scanCnt].rssi = r;
    g_scanCnt++;
  }
  /* 强的排前面 */
  for (int i = 0; i < g_scanCnt; i++)
    for (int j = i + 1; j < g_scanCnt; j++)
      if (g_scan[j].rssi > g_scan[i].rssi) {
        NetEntry t = g_scan[i]; g_scan[i] = g_scan[j]; g_scan[j] = t;
      }
}

/* 候选列表：用户点输入框时弹出，也可以完全手打 */
static String scanDatalist() {
  scanOnce();
  String o = F("<datalist id='ssids'>");
  for (int i = 0; i < g_scanCnt; i++) {
    o += F("<option value='");
    o += esc(g_scan[i].ssid.c_str());
    o += F("'></option>");
  }
  o += F("</datalist>");
  return o;
}

/* 扫描结果说明，让用户看到强度和数量，不用猜 */
static String scanHint() {
  if (g_scanCnt == 0) return F("没扫到网络，可以直接手打 WiFi 名称，或刷新页面重扫。");
  String o = F("扫到 ");
  o += g_scanCnt;
  o += F(" 个网络（已去重、按信号排序）：");
  for (int i = 0; i < g_scanCnt && i < 8; i++) {
    o += F("<br>");
    o += esc(g_scan[i].ssid.c_str());
    o += F(" (");
    o += g_scan[i].rssi;
    o += F("dBm)");
    if (nbFind(g_scan[i].ssid.c_str()) >= 0) o += F(" <b>已记住</b>");
  }
  return o;
}

/* ==================== 首页 ==================== */

static String pageIndex() {
  String p;
  p.reserve(4096);
  p += F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
         "<meta name='viewport' content='width=device-width,initial-scale=1'>"
         "<title>uart_bridge 配网</title><style>"
         "body{font-family:-apple-system,'Microsoft YaHei',sans-serif;max-width:430px;"
         "margin:0 auto;padding:20px;background:#f4f5f7;color:#222}"
         "h2{font-size:19px;margin:0 0 4px}.sub{font-size:12px;color:#888;margin-bottom:16px}"
         "label{display:block;margin:14px 0 6px;font-size:13px;color:#555}"
         "input,select{width:100%;padding:10px;border:1px solid #d0d0d0;border-radius:8px;"
         "font-size:15px;background:#fff;box-sizing:border-box}"
         "button{width:100%;padding:13px;border:0;border-radius:8px;font-size:16px;color:#fff}"
         ".b1{background:#2b7de9;margin-top:22px}.b2{background:#8a8f99;margin-top:10px}"
         ".b3{background:#d9534f;margin-top:10px}"
         ".hint{font-size:12px;color:#999;margin-top:16px;line-height:1.7}"
         ".mem{display:flex;align-items:center;gap:6px;margin:6px 0;font-size:14px}"
         ".mem span{flex:1;word-break:break-all}"
         ".mem form{margin:0;display:inline}"
         ".sm{width:auto;padding:6px 12px;font-size:13px;border-radius:6px;background:#2b7de9;color:#fff;border:0}"
         ".sm.d{background:#d9534f}"
         "hr{border:0;border-top:1px solid #e2e4e8;margin:24px 0}</style></head><body>"
         "<h2>uart_bridge 配网</h2><div class='sub'>串口 ↔ MQTT 透明桥 · v");
  p += FW_VERSION;
  p += F("</div><form method='post' action='/save'>"
         "<label>WiFi 名称（可手打，也可点开选附近）</label><input name='ssid' list='ssids' value='");
  p += esc(cfg.ssid);
  p += F("' maxlength='32' autocomplete='off' placeholder='例如 CMCC-d4Yz'>");
  p += scanDatalist();
  p += F("<div class='hint'>");
  p += scanHint();
  p += F("</div>");

  /* 已记住的 WiFi：点"用"把名字填进上面输入框（密码留空就用记住的），点"删"移除 */
  if (nb.cnt > 0) {
    p += F("<div class='hint' style='margin-top:8px'>已记住的 WiFi（共 ");
    p += (unsigned)nb.cnt;
    p += F(" 组，密码不外显；点「用」填进上面，密码留空即可）：</div>");
    for (int i = 0; i < nb.cnt; i++) {
      p += F("<div class='mem'><span>");
      p += esc(nb.items[i].ssid);
      p += F("</span><button type='button' class='sm' data-s='");
      p += esc(nb.items[i].ssid);
      p += F("' onclick=\"document.querySelector('[name=ssid]').value=this.dataset.s\">用</button>");
      p += F("<form method='post' action='/wifidel' "
             "onsubmit=\"return confirm('从已记住列表里删掉这个 WiFi？')\">"
             "<input type='hidden' name='ssid' value='");
      p += esc(nb.items[i].ssid);
      p += F("'><button class='sm d' type='submit'>删</button></form></div>");
    }
  }

  p += F("<label>WiFi 密码</label><input name='pass' type='password' placeholder='");
  p += (cfg.pass[0] ? F("已保存，留空不改") : F("必填"));
  p += F("' autocomplete='off'><label>Broker 地址</label><input name='host' value='");
  p += esc(cfg.host);
  p += F("'><label>Broker 端口</label><input name='port' value='");
  p += cfg.port;
  p += F("'><label>Broker 用户名（可空）</label><input name='user' value='");
  p += esc(cfg.user);
  p += F("'><label>Broker 密码</label><input name='mpass' type='password' placeholder='");
  p += (cfg.mpass[0] ? F("已保存，留空不改") : F("可空"));
  p += F("'><label>设备 ID（topic 用，兼 clientId）</label><input name='devid' value='");
  p += esc(cfg.devid);
  p += F("'><label>topic 前缀</label><input name='prefix' value='");
  p += esc(cfg.prefix);
  p += F("'><label>串口波特率（须与主机一致）</label><select name='baud'>");

  static const uint32_t kBauds[] = {9600, 19200, 38400, 57600, 115200, 230400};
  for (uint8_t i = 0; i < sizeof(kBauds) / sizeof(kBauds[0]); i++) {
    p += F("<option value='");
    p += kBauds[i];
    p += (cfg.baud == kBauds[i] ? F("' selected>") : F("'>"));
    p += kBauds[i];
    p += F("</option>");
  }

  p += F("</select><button class='b1' type='submit'>保存并重启</button></form>"
         "<hr>"
         "<form method='post' action='/clear' "
         "onsubmit=\"return confirm('清 WiFi 与 Broker 密码？其它配置保留')\">"
         "<button class='b2' type='submit'>清 WiFi 与 Broker 密码</button></form>"
         "<form method='post' action='/factory' "
         "onsubmit=\"return confirm('恢复出厂？全部配置回默认')\">"
         "<button class='b3' type='submit'>恢复出厂</button></form>"
         "<div class='hint'>不联网也能清：按住 GPIO2 上的重置键<br>"
         "满 10 秒 = 清 WiFi（全部已记住的）、Broker 密码和 token<br>"
         "满 30 秒 = 恢复出厂<br>"
         "上电时不要按键 —— 按住上电会进不了启动。</div>"
         "</body></html>");
  return p;
}

/* ==================== 路由 ==================== */

static void handleRoot() {
  echoLine(String(F("GET / 来自 ")) + srv.client().remoteIP().toString());
  cfgEchoAll("当前配置");
  srv.send(200, "text/html; charset=utf-8", pageIndex());
}

static void handleSave() {
  Config t = cfg;

  echoLine(F("POST /save 收到，开始解析表单"));
  Serial.print(F("[CFG] args="));
  Serial.println(srv.args());
  for (int i = 0; i < (int)srv.args(); i++) {
    echoKV(srv.argName(i).c_str(), srv.arg(i));
  }

  String ssid   = srv.arg("ssid");
  String pass   = srv.arg("pass");
  String host   = srv.arg("host");
  String port   = srv.arg("port");
  String user   = srv.arg("user");
  String mpass  = srv.arg("mpass");
  String devid  = srv.arg("devid");
  String prefix = srv.arg("prefix");
  String baud   = srv.arg("baud");

  if (ssid.length() == 0) {
    echoLine(F("!!! 拒绝：WiFi 名称为空"));
    srv.send(400, "text/html; charset=utf-8", pageErr(F("WiFi 名称不能为空")));
    return;
  }
  if (ssid.length() > 32) {
    echoLine(F("!!! 拒绝：WiFi 名称超过 32 字节"));
    srv.send(400, "text/html; charset=utf-8", pageErr(F("WiFi 名称最长 32 个字符")));
    return;
  }
  if (prefix.length() && !cfgValidPrefix(prefix.c_str())) {
    echoLine(String(F("!!! 拒绝：topic 前缀不合法 '")) + prefix + F("'"));
    srv.send(400, "text/html; charset=utf-8",
             pageErr(F("topic 前缀只能用小写字母/数字/-/_，长度 1-16，不能含 / # + 空格")));
    return;
  }
  if (devid.length() && !cfgValidDevid(devid.c_str())) {
    echoLine(String(F("!!! 拒绝：设备 ID 不合法 '")) + devid + F("'"));
    srv.send(400, "text/html; charset=utf-8",
             pageErr(F("设备 ID 只能用小写字母/数字/-/_，长度 1-24")));
    return;
  }
  long pv = port.toInt();
  if (pv <= 0 || pv > 65535) {
    echoLine(String(F("!!! 拒绝：Broker 端口不合法 '")) + port + F("'"));
    srv.send(400, "text/html; charset=utf-8", pageErr(F("Broker 端口不合法")));
    return;
  }
  long b = baud.toInt();
  if (!cfgValidBaud((uint32_t)b)) {
    echoLine(String(F("!!! 拒绝：波特率不合法 '")) + baud + F("'"));
    srv.send(400, "text/html; charset=utf-8", pageErr(F("波特率不在允许范围")));
    return;
  }

  /* 密码留空：如果这个 ssid 在已记住列表里，就用记住的密码（从列表里点"用"的场景） */
  String passUsed = pass;
  if (passUsed.length() == 0) {
    int ix = nbFind(ssid.c_str());
    if (ix >= 0) passUsed = String(nb.items[ix].pass);
  }

  setStr(t.ssid, sizeof(t.ssid), ssid);
  if (passUsed.length()) setStr(t.pass, sizeof(t.pass), passUsed);    /* 留空 = 不改 */
  if (host.length())  setStr(t.host,  sizeof(t.host),  host);
  if (user.length())  setStr(t.user,  sizeof(t.user),  user);
  if (mpass.length()) setStr(t.mpass, sizeof(t.mpass), mpass);
  if (devid.length())  setStr(t.devid,  sizeof(t.devid),  devid);
  if (prefix.length()) setStr(t.prefix, sizeof(t.prefix), prefix);
  t.port = (uint16_t)pv;
  t.baud = (uint32_t)b;

  if (t.pass[0] == 0) {
    echoLine(F("!!! 拒绝：WiFi 密码为空（表单里密码框是空的；已有密码时留空才表示不改）"));
    srv.send(400, "text/html; charset=utf-8",
             pageErr(F("WiFi 密码为空：空密码会被判成未配置，设备会一直开热点。不支持无密码网络。")));
    return;
  }
  if (passUsed.length() && passUsed.length() < 8) {
    echoLine(String(F("!!! 拒绝：WiFi 密码太短，长度 ")) + passUsed.length());
    srv.send(400, "text/html; charset=utf-8",
             pageErr(String(F("WiFi 密码只有 ")) + passUsed.length() +
                     F(" 位：WPA2 要求 8-63 位，多半是打错了或漏了字符。")));
    return;
  }

  cfg = t;
  cfgEchoAll("即将写入 Flash 的配置");
  bool ok = cfgSave();
  if (ok) { nbUpsert(cfg.ssid, cfg.pass); nbSave(); }   /* 加进 WiFi 书，下次就近能连 */
  echoLine(ok ? F(">>> 写盘成功，重启中") : F(">>> 写盘失败！"));

  srv.send(200, "text/html; charset=utf-8",
           ok ? pageDone(String(F("已保存：")) + esc(cfg.ssid),
                         String(F("设备重启后去连 ")) + esc(cfg.ssid) +
                         F("，请把手机切回原来的 WiFi。"))
              : pageErr(F("写入 Flash 失败，请重试")));
  Serial.flush();
  delay(1500);
  ESP.restart();
}

static void handleClear() {
  echoLine(F("POST /clear 清 WiFi 与 Broker 密码"));
  cfgClearSecrets();
  cfgSave();
  cfgEchoAll("清除后的配置");
  srv.send(200, "text/html; charset=utf-8",
           pageDone("已清除", "WiFi 与 Broker 密码已清空，设备重启后开热点。"));
  Serial.flush();
  delay(500);
  ESP.restart();
}

static void handleFactory() {
  echoLine(F("POST /factory 恢复出厂"));
  cfgDefaults(cfg);
  cfgDeriveDevid();
  cfgSave();
  nbClearWifi();          /* 已记住的 WiFi 和 token 一起清 */
  nbSave();
  cfgEchoAll("出厂后的配置");
  srv.send(200, "text/html; charset=utf-8",
           pageDone("已恢复出厂", "全部配置回默认，设备重启后开热点。"));
  Serial.flush();
  delay(500);
  ESP.restart();
}

/* 从已记住列表里删掉一组（当前正在用的那组不让删） */
static void handleWifiDelete() {
  String ssid = srv.arg("ssid");
  echoLine(String(F("POST /wifidel ssid=")) + ssid);
  if (ssid.length() == 0) {
    srv.send(400, "text/html; charset=utf-8", pageErr(F("缺少 ssid")));
    return;
  }
  if (ssid == String(cfg.ssid)) {
    srv.send(400, "text/html; charset=utf-8",
             pageErr(F("这一组是当前正在用的，不能删。要换走，先在表单里改成别的 WiFi 保存。")));
    return;
  }
  int ix = nbFind(ssid.c_str());
  if (ix >= 0) {
    for (int i = ix; i < nb.cnt - 1; i++) nb.items[i] = nb.items[i + 1];
    nb.cnt--;
    memset(&nb.items[nb.cnt], 0, sizeof(WifiEntry));
    nbSave();
    echoLine(String(F(">>> 已删除，现剩 ")) + (unsigned)nb.cnt + F(" 组"));
  }
  srv.sendHeader("Location", "http://192.168.4.1/", true);
  srv.send(302, "text/plain", "");
}

static void handleNotFound() {
  srv.sendHeader("Location", "http://192.168.4.1/", true);
  srv.send(302, "text/plain", "");
}

/* ==================== 对外 ==================== */

bool webcfgActive() { return s_active; }

void webcfgStart() {
  if (s_active) return;

  WiFi.persistent(false);
  /* AP_STA：热点开着的同时，主循环还能后台试连 STA */
  WiFi.mode(WIFI_AP_STA);

  char name[32];
  snprintf(name, sizeof(name), "UARTBRIDGE-%04X", (unsigned)(ESP.getChipId() & 0xFFFF));
  WiFi.softAP(name, "");          /* 开放热点 */
  delay(120);

  if (!s_routesBound) {
    srv.on("/",        HTTP_GET,  handleRoot);
    srv.on("/save",    HTTP_POST, handleSave);
    srv.on("/clear",   HTTP_POST, handleClear);
    srv.on("/factory", HTTP_POST, handleFactory);
    srv.on("/wifidel", HTTP_POST, handleWifiDelete);
    srv.onNotFound(handleNotFound);
    s_routesBound = true;
  }

  dns.start(53, "*", WiFi.softAPIP());
  srv.begin();
  s_active = true;

  echoLine(String(F("热点已开：")) + name + F("  http://") + WiFi.softAPIP().toString());
  echoLine(F("配网期间串口会打印 [CFG] 回显，看到的密码是明文"));
}

void webcfgStop() {
  if (!s_active) return;
  srv.stop();
  dns.stop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  s_active = false;
}

void webcfgLoop() {
  if (!s_active) return;
  dns.processNextRequest();
  srv.handleClient();
}
