#include "tui.hpp"

#include "collector.hpp"
#include "parser.hpp"
#include "stat_docs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <langinfo.h>
#include <locale.h>
#include <ncurses.h>
#include <sstream>
#include <unistd.h>

namespace lots {
namespace {

volatile std::sig_atomic_t g_stop = 0;

void on_signal(int) { g_stop = 1; }

enum Color {
  C_TITLE = 1,
  C_OK,
  C_WARN,
  C_ERR,
  C_DIM,
  C_HL,
  C_RX,
  C_TX,
  C_PKT,
  C_EMPTY,
  C_SPARK,
  C_UDP,
  C_TCP,
  C_FOOT,
  C_HEAD,
  C_BOX,
  C_ACCENT,
  C_SEARCH,
  C_SEARCH_CUR,
};

const char* kFeatured[] = {
    "rx_evs",         "tx_evs",        "udp_in_dgrams", "udp_out_dgrams",
    "tcp_in_segs",    "tcp_out_segs",  "pio_pkts",      "ctpio_pkts",
    "k_polls",        "u_polls",       "interrupts",    "periodic_polls",
    "sock_wakes_rx",  "sock_wakes_tx", "retransmits",   "unlock_slow",
};

bool g_utf8 = true;
int g_xoff = 0;
int g_content_w = 0;
int g_emit_vy = -1;
int g_current_hit_vy = -1;
int g_clip_top = 0;
int g_clip_bot = 1 << 30;
std::string g_search;
std::vector<int>* g_hits = nullptr;

const char* blk_full() { return g_utf8 ? "█" : "#"; }
const char* blk_empty() { return g_utf8 ? "░" : "-"; }
const char* spark_glyphs[] = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
const char* eighths[] = {"", "▏", "▎", "▍", "▌", "▋", "▊", "▉", "█"};

int clampi(int v, int lo, int hi) {
  return std::max(lo, std::min(hi, v));
}

int bar_color(double frac, bool problem = false) {
  if (problem) return C_ERR;
  if (frac >= 0.90) return C_ERR;
  if (frac >= 0.70) return C_WARN;
  return C_OK;
}

size_t utf8_next(const std::string& s, size_t i) {
  if (i >= s.size()) return s.size();
  unsigned char c = static_cast<unsigned char>(s[i]);
  if ((c & 0x80) == 0) return i + 1;
  if ((c & 0xE0) == 0xC0) return std::min(s.size(), i + 2);
  if ((c & 0xF0) == 0xE0) return std::min(s.size(), i + 3);
  if ((c & 0xF8) == 0xF0) return std::min(s.size(), i + 4);
  return i + 1;
}

int display_cols(const std::string& s) {
  int n = 0;
  for (size_t i = 0; i < s.size(); i = utf8_next(s, i)) ++n;
  return n;
}

std::string pad_right(const std::string& s, int w) {
  int n = display_cols(s);
  if (n >= w) return s;
  return s + std::string(static_cast<size_t>(w - n), ' ');
}

std::vector<std::string> wrap_text(const std::string& text, int width) {
  std::vector<std::string> out;
  if (width < 8) width = 8;
  std::istringstream in(text);
  std::string raw;
  bool prev_blank = true;
  while (std::getline(in, raw)) {
    while (!raw.empty() && (raw.back() == '\r' || raw.back() == ' '))
      raw.pop_back();
    if (raw.empty()) {
      if (!prev_blank) {
        out.emplace_back();
        prev_blank = true;
      }
      continue;
    }
    prev_blank = false;
    size_t i = 0;
    while (i < raw.size()) {
      int cols = 0;
      size_t j = i;
      size_t last_sp = std::string::npos;
      while (j < raw.size() && cols < width) {
        if (raw[j] == ' ') last_sp = j;
        j = utf8_next(raw, j);
        ++cols;
      }
      if (j >= raw.size()) {
        out.push_back(raw.substr(i));
        break;
      }
      size_t cut =
          (last_sp != std::string::npos && last_sp > i) ? last_sp : j;
      out.push_back(raw.substr(i, cut - i));
      i = cut;
      while (i < raw.size() && raw[i] == ' ') ++i;
    }
  }
  while (!out.empty() && out.back().empty()) out.pop_back();
  return out;
}

int max_stat_name_width(const StackSnapshot& s) {
  int w = display_cols("counter");
  for (const auto& kv : s.stats) w = std::max(w, display_cols(kv.first));
  return w;
}

int max_stat_section_width(const StackSnapshot& s) {
  int w = display_cols("section");
  for (const auto& kv : s.stat_section) w = std::max(w, display_cols(kv.second));
  return w;
}

size_t skip_cols(const std::string& s, int n) {
  size_t i = 0;
  while (n > 0 && i < s.size()) {
    i = utf8_next(s, i);
    --n;
  }
  return i;
}

void note_width(int x) {
  if (x > g_content_w) g_content_w = x;
}

size_t icase_find(const std::string& hay, const std::string& needle,
                  size_t from = 0) {
  if (needle.empty() || from > hay.size()) return std::string::npos;
  const size_t n = needle.size();
  if (n > hay.size() - from) return std::string::npos;
  for (size_t i = from; i + n <= hay.size(); ++i) {
    bool ok = true;
    for (size_t j = 0; j < n; ++j) {
      unsigned char a = static_cast<unsigned char>(hay[i + j]);
      unsigned char b = static_cast<unsigned char>(needle[j]);
      if (std::tolower(a) != std::tolower(b)) {
        ok = false;
        break;
      }
    }
    if (ok) return i;
  }
  return std::string::npos;
}

bool icase_has(const std::string& hay, const std::string& needle) {
  return icase_find(hay, needle) != std::string::npos;
}

// Byte length of a UTF-8 prefix that occupies at most max_cols cells.
// Never splits a codepoint (avoids a garbled cell that shifts later rows).
int utf8_bytes_for_cols(const char* p, int nbytes, int max_cols) {
  if (!p || nbytes <= 0 || max_cols <= 0) return 0;
  int i = 0;
  int cols = 0;
  while (i < nbytes && cols < max_cols) {
    unsigned char c = static_cast<unsigned char>(p[i]);
    int clen = 1;
    if ((c & 0x80) == 0)
      clen = 1;
    else if ((c & 0xE0) == 0xC0)
      clen = 2;
    else if ((c & 0xF0) == 0xE0)
      clen = 3;
    else if ((c & 0xF8) == 0xF0)
      clen = 4;
    if (i + clen > nbytes) break;
    i += clen;
    ++cols;
  }
  return i;
}

void put(int y, int x, const std::string& s, int color = 0, int attr = 0) {
  int rows, cols;
  getmaxyx(stdscr, rows, cols);
  note_width(x + display_cols(s));
  if (g_emit_vy >= 0 && !g_search.empty() && icase_has(s, g_search)) {
    if (g_hits && (g_hits->empty() || g_hits->back() != g_emit_vy))
      g_hits->push_back(g_emit_vy);
  }
  int orig_x = x;
  x -= g_xoff;
  if (y < g_clip_top || y >= g_clip_bot || y < 0 || y >= rows || cols <= 0)
    return;
  if (x < cols) {
    const char* p = s.c_str();
    int n = static_cast<int>(s.size());
    int dx = x;
    if (dx < 0) {
      size_t off = skip_cols(s, -dx);
      if (off < s.size()) {
        p = s.c_str() + off;
        n = static_cast<int>(s.size() - off);
        dx = 0;
      } else {
        n = 0;
      }
    }
    int nb = utf8_bytes_for_cols(p, n, cols - dx);
    if (nb > 0) {
      if (color) attron(COLOR_PAIR(color));
      if (attr) attron(attr);
      mvaddnstr(y, dx, p, nb);
      if (attr) attroff(attr);
      if (color) attroff(COLOR_PAIR(color));
    }
  }
  if (g_emit_vy < 0 || g_search.empty()) return;
  int pair = (g_emit_vy == g_current_hit_vy) ? C_SEARCH_CUR : C_SEARCH;
  size_t pos = 0;
  while ((pos = icase_find(s, g_search, pos)) != std::string::npos) {
    int hx = orig_x + display_cols(s.substr(0, pos)) - g_xoff;
    std::string piece = s.substr(pos, g_search.size());
    int hw = display_cols(piece);
    if (hx < cols && hx + hw > 0) {
      int dx = hx;
      const char* p = piece.c_str();
      int n = static_cast<int>(piece.size());
      if (dx < 0) {
        size_t off = skip_cols(piece, -dx);
        if (off >= piece.size()) {
          pos += g_search.size();
          continue;
        }
        p = piece.c_str() + off;
        n = static_cast<int>(piece.size() - off);
        dx = 0;
      }
      int nb = utf8_bytes_for_cols(p, n, cols - dx);
      if (nb > 0) {
        attron(COLOR_PAIR(pair) | A_BOLD);
        mvaddnstr(y, dx, p, nb);
        attroff(COLOR_PAIR(pair) | A_BOLD);
      }
      (void)hw;
    }
    pos += std::max<size_t>(g_search.size(), 1);
  }
}

void hline_row(int y, int x, int n, int color = C_BOX) {
  int rows, cols;
  getmaxyx(stdscr, rows, cols);
  if (y < g_clip_top || y >= g_clip_bot || y < 0 || y >= rows) return;
  n = std::min(n, cols - x);
  if (n <= 0) return;
  if (color) attron(COLOR_PAIR(color));
  mvhline(y, x, ACS_HLINE, n);
  if (color) attroff(COLOR_PAIR(color));
}

void draw_bar(int y, int x, int width, double frac, int fill_color) {
  if (width <= 0) return;
  note_width(x + width);
  frac = std::max(0.0, std::min(1.0, frac));
  double cells = frac * width;
  int full = static_cast<int>(cells);
  int rem = static_cast<int>(std::round((cells - full) * 8.0));
  if (rem == 8) {
    full++;
    rem = 0;
  }
  full = clampi(full, 0, width);

  attron(COLOR_PAIR(fill_color));
  int cx = x;
  for (int i = 0; i < full; ++i) {
    put(y, cx++, blk_full(), fill_color);
  }
  attroff(COLOR_PAIR(fill_color));
  if (full < width && rem > 0 && g_utf8) {
    put(y, cx++, eighths[rem], fill_color);
    full++;  // consumed one column
  }
  attron(COLOR_PAIR(C_EMPTY));
  for (int i = cx; i < x + width; ++i) {
    put(y, i, blk_empty(), C_EMPTY);
  }
  attroff(COLOR_PAIR(C_EMPTY));
}

std::string sparkline(const std::vector<double>& v, int width) {
  if (width <= 0) return {};
  std::string out;
  if (v.empty()) {
    for (int i = 0; i < width; ++i) out += g_utf8 ? " " : " ";
    return out;
  }
  int n = static_cast<int>(v.size());
  int start = n > width ? n - width : 0;
  double mx = 0;
  for (int i = start; i < n; ++i) mx = std::max(mx, v[static_cast<size_t>(i)]);
  int pad = width - (n - start);
  for (int i = 0; i < pad; ++i) out += " ";
  for (int i = start; i < n; ++i) {
    double x = v[static_cast<size_t>(i)];
    if (!g_utf8) {
      out += (mx <= 0 || x <= 0) ? " " : (x / mx >= 0.5 ? "#" : ".");
      continue;
    }
    if (mx <= 0 || x <= 0) {
      out += " ";
      continue;
    }
    int idx = static_cast<int>(std::round((x / mx) * 7.0));
    idx = clampi(idx, 0, 7);
    out += spark_glyphs[idx];
  }
  return out;
}

std::string opt_flag(const StackSnapshot& s, const std::string& name,
                     const std::string& tag) {
  auto it = s.opts.find(name);
  if (it == s.opts.end()) return {};
  if (it->second == "0" || it->second == "\"\"") return {};
  return tag;
}

struct App {
  Config cfg;
  History hist;
  View view = View::Detail;
  View prev_view = View::Detail;
  int stack_idx = 0;
  int scroll = 0;
  int max_scroll = 0;
  int col_scroll = 0;
  int max_hscroll = 0;
  int page_rows = 10;
  bool paused = false;
  bool hide_zero = true;
  int sort_mode = 0;  // 0 rate, 1 name, 2 value
  std::map<std::string, OptDoc> docs;
  std::string docs_status;
  struct EnvRow {
    std::string name;
    std::string value;
    bool proc = false;
  };
  std::vector<EnvRow> env_rows;
  std::vector<int> env_item_vy;
  int env_sel = 0;
  int env_stack_id = -1;
  bool env_doc_open = false;
  struct StatRow {
    std::string section;
    std::string name;
    uint64_t value = 0;
    double rate = 0;
  };
  std::vector<StatRow> stat_rows;
  std::vector<int> stat_item_vy;
  int stat_sel = 0;
  int stat_stack_id = -1;
  bool stat_doc_open = false;
  enum class Prompt { None, File, Search };
  Prompt prompt = Prompt::None;
  std::string prompt_path;
  int prompt_cur = 0;
  std::string search;
  std::string search_buf;
  std::string search_saved;
  std::vector<int> search_hits;
  int search_hit = 0;
  bool search_jump = false;
  std::string last_error;

  std::string needle() const {
    return prompt == Prompt::Search ? search_buf : search;
  }

  std::string& edit_buf() {
    return prompt == Prompt::Search ? search_buf : prompt_path;
  }

  const DumpSnapshot* latest() const { return hist.latest(); }

  const StackSnapshot* current_stack() const {
    const auto* d = latest();
    if (!d || d->stacks.empty()) return nullptr;
    int i = clampi(stack_idx, 0, static_cast<int>(d->stacks.size()) - 1);
    return &d->stacks[static_cast<size_t>(i)];
  }

  void refresh_now() {
    auto cr = collect_lots(cfg);
    DumpSnapshot snap = parse_lots(cr.output);
    snap.t = std::chrono::steady_clock::now();
    snap.status = cr.status;
    snap.collect_ms = cr.elapsed_ms;
    snap.error = cr.error;
    if (snap.error.empty() && cr.status != 0 && snap.stacks.empty()) {
      std::string msg = cr.output;
      if (msg.size() > 200) msg.resize(200);
      snap.error = msg.empty() ? ("onload_stackdump exit " +
                                  std::to_string(cr.status))
                               : trim_one_line(msg);
    }
    bool failed = !snap.error.empty() && snap.stacks.empty();
    if (failed && hist.latest() && !hist.latest()->stacks.empty()) {
      last_error = snap.error;
      return;
    }
    last_error = snap.error;
    hist.push(std::move(snap));
    const auto* d = latest();
    if (d && !d->stacks.empty()) {
      stack_idx = clampi(stack_idx, 0, static_cast<int>(d->stacks.size()) - 1);
      if (d->stacks.size() > 1 && view == View::Detail && hist.samples.size() == 1)
        view = View::Overview;
    }
  }

  static std::string trim_one_line(std::string s) {
    for (char& c : s)
      if (c == '\n' || c == '\r') c = ' ';
    return s;
  }

  static std::string trim_ws(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
  }

  static std::string expand_path(std::string path) {
    if (path.empty() || path[0] != '~') return path;
    if (path.size() > 1 && path[1] != '/') return path;
    const char* home = std::getenv("HOME");
    if (!home) return path;
    return std::string(home) + path.substr(1);
  }

  void begin_load_prompt() {
    prompt = Prompt::File;
    prompt_path = cfg.file;
    prompt_cur = static_cast<int>(prompt_path.size());
  }

  void begin_search_prompt() {
    prompt = Prompt::Search;
    search_saved = search;
    search_buf = search;
    prompt_cur = static_cast<int>(search_buf.size());
    search_jump = true;
  }

  void next_match(int dir) {
    std::string q = needle();
    if (q.empty()) {
      last_error = "no search — press /";
      return;
    }
    if (search_hits.empty()) {
      last_error = "no match";
      return;
    }
    int n = static_cast<int>(search_hits.size());
    search_hit = (search_hit + dir % n + n) % n;
    search_jump = true;
    last_error.clear();
  }

  void apply_lots_source(std::string path) {
    path = expand_path(trim_ws(std::move(path)));
    std::string prev = cfg.file;
    cfg.file = path;
    auto cr = collect_lots(cfg);
    DumpSnapshot snap = parse_lots(cr.output);
    snap.t = std::chrono::steady_clock::now();
    snap.status = cr.status;
    snap.collect_ms = cr.elapsed_ms;
    snap.error = cr.error;
    if (snap.error.empty() && cr.status != 0 && snap.stacks.empty()) {
      std::string msg = cr.output;
      if (msg.size() > 200) msg.resize(200);
      snap.error = msg.empty() ? ("onload_stackdump exit " +
                                  std::to_string(cr.status))
                               : trim_one_line(msg);
    }
    if (snap.stacks.empty() && !path.empty()) {
      cfg.file = prev;
      last_error = snap.error.empty() ? ("cannot load " + path) : snap.error;
      return;
    }
    last_error = snap.error;
    hist.samples.clear();
    hist.push(std::move(snap));
    scroll = 0;
    col_scroll = 0;
    stack_idx = 0;
    const auto* d = latest();
    if (d && d->stacks.size() > 1)
      view = View::Overview;
    else if (view == View::Help)
      view = View::Detail;
  }

  void init_colors() {
    if (!has_colors()) return;
    start_color();
    use_default_colors();
    init_pair(C_TITLE, COLOR_CYAN, -1);
    init_pair(C_OK, COLOR_GREEN, -1);
    init_pair(C_WARN, COLOR_YELLOW, -1);
    init_pair(C_ERR, COLOR_RED, -1);
    init_pair(C_DIM, COLOR_WHITE, -1);
    init_pair(C_HL, COLOR_BLACK, COLOR_CYAN);
    init_pair(C_RX, COLOR_GREEN, -1);
    init_pair(C_TX, COLOR_MAGENTA, -1);
    init_pair(C_PKT, COLOR_BLUE, -1);
    init_pair(C_EMPTY, COLOR_WHITE, -1);
    init_pair(C_SPARK, COLOR_CYAN, -1);
    init_pair(C_UDP, COLOR_YELLOW, -1);
    init_pair(C_TCP, COLOR_GREEN, -1);
    init_pair(C_FOOT, COLOR_BLACK, COLOR_CYAN);
    init_pair(C_HEAD, COLOR_WHITE, -1);
    init_pair(C_BOX, COLOR_CYAN, -1);
    init_pair(C_ACCENT, COLOR_WHITE, -1);
    init_pair(C_SEARCH, COLOR_BLACK, COLOR_YELLOW);
    init_pair(C_SEARCH_CUR, COLOR_BLACK, COLOR_GREEN);
  }

  void draw() {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    erase();
    g_xoff = 0;
    g_content_w = 0;
    g_clip_top = 0;
    g_clip_bot = rows;
    draw_header(cols);
    int header_h = 3;
    int footer_h = 1;
    int body_top = header_h;
    int body_bot = rows - footer_h;
    page_rows = std::max(1, body_bot - body_top);
    int vy = 0;

    auto emit = [&](auto fn) {
      int y = body_top + vy - scroll;
      g_emit_vy = vy;
      fn(y);
      vy++;
    };

    std::vector<int> collected;
    g_hits = &collected;
    g_search = needle();
    if (!search_hits.empty() && search_hit >= 0 &&
        search_hit < static_cast<int>(search_hits.size()))
      g_current_hit_vy = search_hits[static_cast<size_t>(search_hit)];
    else
      g_current_hit_vy = -1;

    g_content_w = 0;
    g_xoff = col_scroll;
    g_clip_top = body_top;
    g_clip_bot = std::max(body_top, body_bot);
    if (view == View::Help) {
      draw_help(emit, cols);
    } else if (view == View::Raw) {
      draw_raw(emit);
    } else if (view == View::Overview) {
      draw_overview(emit, cols);
    } else if (view == View::Stats) {
      draw_stats(emit, cols);
    } else if (view == View::Env) {
      draw_env(emit, cols);
    } else {
      draw_detail(emit, cols);
    }
    g_xoff = 0;
    g_emit_vy = -1;
    g_clip_top = 0;
    g_clip_bot = rows;
    g_hits = nullptr;
    search_hits = std::move(collected);
    if (search_hits.empty())
      search_hit = 0;
    else if (search_hit >= static_cast<int>(search_hits.size()))
      search_hit = 0;

    max_scroll = std::max(0, vy - (body_bot - body_top));
    scroll = clampi(scroll, 0, max_scroll);
    if (search_jump && !search_hits.empty()) {
      int hit_vy = search_hits[static_cast<size_t>(search_hit)];
      if (hit_vy < scroll || hit_vy >= scroll + page_rows)
        scroll = clampi(hit_vy, 0, max_scroll);
      search_jump = false;
    }
    max_hscroll = std::max(0, g_content_w - cols);
    col_scroll = clampi(col_scroll, 0, max_hscroll);
    draw_footer(rows, cols);
    wnoutrefresh(stdscr);
    doupdate();
  }

  void draw_header(int cols) {
    const auto* d = latest();
    std::string left = " onload lots ";
    put(0, 0, std::string(static_cast<size_t>(cols), ' '), C_HL);
    attron(COLOR_PAIR(C_HL) | A_BOLD);
    mvaddnstr(0, 0, left.c_str(), cols);
    attroff(COLOR_PAIR(C_HL) | A_BOLD);

    std::string mid;
    if (d) {
      mid = std::to_string(d->stacks.size()) + " stack" +
            (d->stacks.size() == 1 ? "" : "s");
      if (paused) mid += "  PAUSED";
      if (cfg.sudo) mid += "  sudo";
      if (!cfg.file.empty()) {
        mid += "  FILE";
      } else {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "  %.0f ms", d->collect_ms);
        mid += buf;
      }
    }
    attron(COLOR_PAIR(C_HL));
    int mx = std::max(0, (cols - static_cast<int>(mid.size())) / 2);
    mvaddnstr(0, mx, mid.c_str(), cols - mx);
    attroff(COLOR_PAIR(C_HL));

    std::string right;
    if (!cfg.file.empty()) {
      right = cfg.file;
      if (static_cast<int>(right.size()) > 36)
        right = "..." + right.substr(right.size() - 33);
      right += ' ';
    } else {
      char buf[64];
      std::snprintf(buf, sizeof(buf), "every %.1fs ", cfg.interval_sec);
      right = buf;
    }
    int rx = cols - static_cast<int>(right.size());
    if (rx > 0) {
      attron(COLOR_PAIR(C_HL));
      mvaddstr(0, rx, right.c_str());
      attroff(COLOR_PAIR(C_HL));
    }

    // stack tabs
    int x = 1;
    if (d && !d->stacks.empty()) {
      for (size_t i = 0; i < d->stacks.size(); ++i) {
        const auto& s = d->stacks[i];
        std::string lab = " " + std::to_string(s.id);
        if (!s.name.empty()) lab += " " + s.name;
        lab += " ";
        int col = (static_cast<int>(i) == stack_idx) ? C_HL : C_DIM;
        int attr = (static_cast<int>(i) == stack_idx) ? A_BOLD : 0;
        if (x + static_cast<int>(lab.size()) >= cols - 1) break;
        put(1, x, lab, col, attr);
        x += static_cast<int>(lab.size()) + 1;
      }
    } else {
      put(1, 1, "no stacks", C_WARN);
    }
    hline_row(2, 0, cols, C_BOX);
  }

  void draw_footer(int rows, int cols) {
    if (prompt != Prompt::None) {
      const char* label = prompt == Prompt::Search
                              ? "/"
                              : " lots file (empty=live): ";
      std::string fill(static_cast<size_t>(std::max(cols, 0)), ' ');
      attron(COLOR_PAIR(C_FOOT));
      mvaddnstr(rows - 1, 0, fill.c_str(), cols);
      std::string shown = std::string(label) + edit_buf();
      if (prompt == Prompt::Search && !search_hits.empty()) {
        char cnt[40];
        std::snprintf(cnt, sizeof(cnt), "   %d/%d", search_hit + 1,
                      static_cast<int>(search_hits.size()));
        shown += cnt;
      } else if (prompt == Prompt::Search && !needle().empty()) {
        shown += "   0 matches";
      }
      mvaddnstr(rows - 1, 0, shown.c_str(), cols);
      int cx = static_cast<int>(std::strlen(label)) + prompt_cur;
      if (cx >= cols) cx = cols - 1;
      if (cx < 0) cx = 0;
      curs_set(1);
      move(rows - 1, cx);
      attroff(COLOR_PAIR(C_FOOT));
      return;
    }
    curs_set(0);
    std::string help;
    if (view == View::Help) {
      help = " hjkl g/G ^U/^D scroll  / search  n/N  ?/Esc close  q quit ";
    } else if ((view == View::Env && env_doc_open) ||
               (view == View::Stats && stat_doc_open)) {
      help = " Esc/Enter close description  j/k scroll  q quit ";
    } else if (view == View::Env || view == View::Stats) {
      help = " j/k select  Enter describe  z zeros  / search  o/s/e/d views  q ";
    } else if (!search.empty()) {
      char buf[128];
      std::snprintf(buf, sizeof(buf), " /%s  %d/%d  n/N next  Esc clear  ",
                    search.c_str(),
                    search_hits.empty() ? 0 : search_hit + 1,
                    static_cast<int>(search_hits.size()));
      help = buf;
    } else {
      help =
          " q quit  / search  f load  hjkl g/G scroll  "
          "tab stack  o/s/e/d views  ? help";
    }
    attron(COLOR_PAIR(C_FOOT));
    mvaddnstr(rows - 1, 0,
              std::string(static_cast<size_t>(std::max(cols, 0)), ' ').c_str(),
              cols);
    mvaddnstr(rows - 1, 0, help.c_str(), cols);
    attroff(COLOR_PAIR(C_FOOT));
    if (!last_error.empty()) {
      put(rows - 1, std::max(0, cols - static_cast<int>(last_error.size()) - 1),
          last_error, C_ERR);
    }
  }

  template <typename Emit>
  void draw_overview(Emit emit, int cols) {
    const auto* d = latest();
    if (!d || d->stacks.empty()) {
      emit([&](int y) { put(y, 2, "waiting for Onload stacks...", C_DIM); });
      emit([&](int y) {
        put(y, 2, "start an accelerated process:  onload ./app", C_DIM);
      });
      if (d && !d->error.empty()) {
        emit([&](int y) { put(y, 2, d->error, C_ERR); });
      }
      return;
    }

    emit([&](int y) {
      put(y, 1, "stacks  (Enter for gauges, s for all counters)", C_DIM);
    });
    emit([&](int y) { (void)y; });

    auto rx_rate = [&](int id) {
      return std::max({hist.rate(id, "rx_evs"), hist.rate(id, "udp_in_dgrams"),
                       hist.rate(id, "tcp_in_segs")});
    };
    auto tx_rate = [&](int id) {
      return std::max({hist.rate(id, "tx_evs"), hist.rate(id, "udp_out_dgrams"),
                       hist.rate(id, "tcp_out_segs")});
    };
    auto best_stat = [&](int id, const char* a, const char* b, const char* c) {
      const char* names[] = {a, b, c};
      const char* best = a;
      double m = -1;
      for (const char* n : names) {
        double r = hist.rate(id, n);
        if (r > m) {
          m = r;
          best = n;
        }
      }
      return best;
    };

    double max_rx = 0, max_tx = 0;
    for (const auto& s : d->stacks) {
      max_rx = std::max(max_rx, rx_rate(s.id));
      max_tx = std::max(max_tx, tx_rate(s.id));
    }
    double max_both = std::max(1e-6, std::max(max_rx, max_tx));

    for (size_t i = 0; i < d->stacks.size(); ++i) {
      const auto& s = d->stacks[i];
      bool sel = static_cast<int>(i) == stack_idx;
      double pu = pkt_util(s.pkt);
      double rxr = rx_rate(s.id);
      double txr = tx_rate(s.id);
      uint64_t drops = 0;
      for (const auto& kv : s.stats)
        if (is_problem_stat(kv.first)) drops += kv.second;

      emit([&](int y) {
        put(y, 0, sel ? ">" : " ", sel ? C_HL : C_DIM);
        char title[256];
        std::snprintf(title, sizeof(title),
                      " #%d  %s  %s  socks %zu  pids %s  age %ds", s.id,
                      s.name.empty() ? "-" : s.name.c_str(),
                      s.lock_state.empty() ? "?" : s.lock_state.c_str(),
                      s.sockets.size(), join_pids(s.pids).c_str(), s.age_secs);
        put(y, 2, title, sel ? C_TITLE : C_HEAD, A_BOLD);
      });

      emit([&](int y) {
        char lab[48];
        std::snprintf(lab, sizeof(lab), "  pkt %s/%s",
                      format_count(s.pkt.alloc).c_str(),
                      format_count(s.pkt.max).c_str());
        put(y, 0, lab, C_DIM);
        int bar_x = 22;
        int bar_w = std::max(10, std::min(36, cols - bar_x - 18));
        draw_bar(y, bar_x, bar_w, pu, bar_color(pu));
        char pct[32];
        std::snprintf(pct, sizeof(pct), " %4.1f%%  free %s", pu * 100.0,
                      format_count(s.pkt.free).c_str());
        put(y, bar_x + bar_w, pct, C_DIM);
      });

      emit([&](int y) {
        put(y, 2, "RX", C_RX, A_BOLD);
        char rbuf[16];
        std::snprintf(rbuf, sizeof(rbuf), "%6s/s", format_rate(rxr).c_str());
        put(y, 5, rbuf, C_RX);
        int bx = 14;
        int bw = std::max(8, (cols - 16) / 2 - 16);
        draw_bar(y, bx, bw, rxr / max_both, C_RX);
        put(y, bx + bw + 2, "TX", C_TX, A_BOLD);
        std::snprintf(rbuf, sizeof(rbuf), "%6s/s", format_rate(txr).c_str());
        put(y, bx + bw + 5, rbuf, C_TX);
        draw_bar(y, bx + bw + 13, bw, txr / max_both, C_TX);
      });

      emit([&](int y) {
        const char* rxn =
            best_stat(s.id, "rx_evs", "udp_in_dgrams", "tcp_in_segs");
        const char* txn =
            best_stat(s.id, "tx_evs", "udp_out_dgrams", "tcp_out_segs");
        auto rxsp = sparkline(hist.series(s.id, rxn, 32), 16);
        auto txsp = sparkline(hist.series(s.id, txn, 32), 16);
        put(y, 2, "rx ", C_DIM);
        put(y, 5, rxsp, C_SPARK);
        put(y, 22, " tx ", C_DIM);
        put(y, 26, txsp, C_SPARK);
        char extra[80];
        std::snprintf(extra, sizeof(extra), "  drops %s  vis %zu",
                      format_count(drops).c_str(), s.vis.size());
        put(y, 44, extra, drops ? C_ERR : C_DIM);
      });

      // VI mini meters
      for (const auto& vi : s.vis) {
        emit([&](int y) {
          char lab[64];
          std::snprintf(lab, sizeof(lab), "  vi%d %-16s", vi.intf,
                        vi.dev.c_str());
          put(y, 0, lab, C_DIM);
          put(y, 24, "RXQ", C_RX);
          draw_bar(y, 28, 14, rxq_util(vi),
                   rxq_util(vi) < 0.15 ? C_WARN : C_RX);
          put(y, 44, "TXQ", C_TX);
          draw_bar(y, 48, 14, txq_util(vi), bar_color(txq_util(vi)));
          char q[40];
          std::snprintf(q, sizeof(q), "  %llu/%llu  %llu/%llu",
                        static_cast<unsigned long long>(vi.rxq_level),
                        static_cast<unsigned long long>(vi.rxq_cap),
                        static_cast<unsigned long long>(vi.txq_level),
                        static_cast<unsigned long long>(vi.txq_cap));
          put(y, 63, q, C_DIM);
        });
      }
      emit([&](int y) { (void)y; });
    }
  }

  template <typename Emit>
  void draw_detail(Emit emit, int cols) {
    const auto* s = current_stack();
    if (!s) {
      emit([&](int y) { put(y, 2, "no stack selected", C_DIM); });
      if (latest() && !latest()->error.empty())
        emit([&](int y) { put(y, 2, latest()->error, C_ERR); });
      return;
    }

    emit([&](int y) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "#%d  %s  %s  nics %d primed %d  uid %d  pids %s", s->id,
                    s->name.empty() ? "-" : s->name.c_str(),
                    s->lock_state.empty() ? "?" : s->lock_state.c_str(),
                    s->nics, s->primed, s->uid, join_pids(s->pids).c_str());
      put(y, 1, buf, C_HEAD, A_BOLD);
    });
    emit([&](int y) {
      std::string flags;
      auto add = [&](const std::string& f) {
        if (!f.empty()) {
          if (!flags.empty()) flags += "  ";
          flags += f;
        }
      };
      add(opt_flag(*s, "EF_INT_DRIVEN", "INT_DRIVEN"));
      add(opt_flag(*s, "EF_PIO", "PIO"));
      add(opt_flag(*s, "EF_CTPIO", "CTPIO"));
      add(opt_flag(*s, "EF_POLL_IN_KERNEL", "KPOLL"));
      add(opt_flag(*s, "EF_MCAST_SEND", "MCAST_SEND"));
      auto spin = s->opts.find("EF_SPIN_USEC");
      if (spin != s->opts.end() && spin->second != "0")
        add("SPIN=" + spin->second);
      char buf[256];
      std::snprintf(buf, sizeof(buf), "age %ds  created %s  %s  %s",
                    s->age_secs, s->creation_time.c_str(),
                    s->onload_ver.c_str(), flags.c_str());
      put(y, 1, buf, C_DIM);
    });
    emit([&](int y) { (void)y; });

    emit([&](int y) { put(y, 1, "packet buffers", C_TITLE, A_BOLD); });
    emit([&](int y) {
      double u = pkt_util(s->pkt);
      char lab[64];
      std::snprintf(lab, sizeof(lab), "alloc %s/%s",
                    format_count(s->pkt.alloc).c_str(),
                    format_count(s->pkt.max).c_str());
      put(y, 1, lab, C_DIM);
      int bx = 22;
      int bw = std::max(12, cols - bx - 16);
      draw_bar(y, bx, bw, u, bar_color(u));
      char pct[24];
      std::snprintf(pct, sizeof(pct), " %5.1f%%", u * 100.0);
      put(y, bx + bw, pct, bar_color(u), A_BOLD);
    });
    emit([&](int y) {
      auto meter = [&](int x, const char* name, uint64_t v, uint64_t maxv,
                       int col) {
        put(y, x, name, col, A_BOLD);
        char n[16];
        std::snprintf(n, sizeof(n), "%6s", format_count(v).c_str());
        int nw = static_cast<int>(std::strlen(name));
        put(y, x + nw + 1, n, col);
        int bw = 12;
        double frac = maxv ? static_cast<double>(v) / maxv : 0;
        draw_bar(y, x + nw + 8, bw, frac, col);
      };
      uint64_t mx =
          std::max(s->pkt.alloc, std::max(s->pkt.rx, s->pkt.tx));
      if (mx == 0) mx = 1;
      meter(1, "RX", s->pkt.rx, mx, C_RX);
      meter(28, "TX", s->pkt.tx, mx, C_TX);
      meter(55, "free", s->pkt.free, std::max(s->pkt.max, uint64_t{1}), C_OK);
    });
    emit([&](int y) {
      char buf[256];
      std::snprintf(buf, sizeof(buf),
                    "ring %s  queued %s  pressure %s  tx_oflow %s  sock %s/%s",
                    format_count(s->pkt.rx_ring).c_str(),
                    format_count(s->pkt.rx_queued).c_str(),
                    format_count(s->pkt.pressure_pool).c_str(),
                    format_count(s->pkt.tx_oflow).c_str(),
                    format_count(s->sock_alloc).c_str(),
                    format_count(s->sock_max).c_str());
      put(y, 1, buf, s->pkt.tx_oflow ? C_ERR : C_DIM);
    });
    emit([&](int y) { (void)y; });

    emit([&](int y) { put(y, 1, "virtual interfaces", C_TITLE, A_BOLD); });
    if (s->vis.empty()) {
      emit([&](int y) { put(y, 3, "(none)", C_DIM); });
    }
    for (const auto& vi : s->vis) {
      emit([&](int y) {
        char lab[80];
        std::snprintf(lab, sizeof(lab), "vi%-2d %-18s ch%-2d  ", vi.intf,
                      vi.dev.c_str(), vi.channel);
        put(y, 1, lab, C_HEAD);
        put(y, 32, "RXQ", C_RX, A_BOLD);
        draw_bar(y, 36, 16, rxq_util(vi),
                 rxq_util(vi) < 0.15 ? C_WARN : C_RX);
        char q[32];
        std::snprintf(q, sizeof(q), " %llu/%llu",
                      static_cast<unsigned long long>(vi.rxq_level),
                      static_cast<unsigned long long>(vi.rxq_cap));
        put(y, 53, q, C_DIM);
      });
      emit([&](int y) {
        put(y, 32, "TXQ", C_TX, A_BOLD);
        draw_bar(y, 36, 16, txq_util(vi), bar_color(txq_util(vi)));
        char q[80];
        std::snprintf(q, sizeof(q), " %llu/%llu  tot_pkts %s  oflow %llu",
                      static_cast<unsigned long long>(vi.txq_level),
                      static_cast<unsigned long long>(vi.txq_cap),
                      format_count(vi.tx_tot_pkts).c_str(),
                      static_cast<unsigned long long>(vi.txq_oflow));
        put(y, 53, q, vi.txq_oflow ? C_ERR : C_DIM);
      });
    }
    emit([&](int y) { (void)y; });

    // rate histogram
    emit([&](int y) {
      put(y, 1, "rates  (from consecutive lots snapshots)", C_TITLE, A_BOLD);
    });
    const int name_w = max_stat_name_width(*s);
    const int x_val = 1 + name_w + 2;
    const int x_rate = x_val + 10 + 1;
    const int x_bar = x_rate + 8 + 2;
    emit([&](int y) {
      put(y, 1, pad_right("counter", name_w), C_DIM);
      put(y, x_val, "     value", C_DIM);
      put(y, x_rate, "      /s", C_DIM);
      put(y, x_bar, "spark", C_DIM);
    });

    struct Row {
      std::string name;
      uint64_t value;
      double rate;
      bool problem;
    };
    std::vector<Row> rows;
    for (const char* n : kFeatured) {
      if (s->stats.find(n) == s->stats.end()) continue;
      rows.push_back({n, stat_of(*s, n), hist.rate(s->id, n),
                      is_problem_stat(n)});
    }
    for (const auto& kv : s->stats) {
      if (!is_problem_stat(kv.first)) continue;
      if (kv.second == 0 && hist.rate(s->id, kv.first) == 0) continue;
      bool already = false;
      for (const auto& r : rows)
        if (r.name == kv.first) already = true;
      if (!already)
        rows.push_back({kv.first, kv.second, hist.rate(s->id, kv.first), true});
    }
    std::sort(rows.begin(), rows.end(),
              [](const Row& a, const Row& b) { return a.rate > b.rate; });

    double max_rate = 0;
    for (const auto& r : rows) max_rate = std::max(max_rate, r.rate);
    if (max_rate <= 0) max_rate = 1;

    int spark_w = clampi(cols - x_bar - 18, 8, 40);
    int bar_w = clampi(cols - x_bar - spark_w - 2, 8, 28);

    for (const auto& r : rows) {
      emit([&](int y) {
        int col = r.problem ? C_ERR : (r.rate > 0 ? C_HEAD : C_DIM);
        put(y, 1, pad_right(r.name, name_w), col);
        char val[12];
        std::snprintf(val, sizeof(val), "%10s", format_count(r.value).c_str());
        put(y, x_val, val, C_DIM);
        char rt[10];
        std::snprintf(rt, sizeof(rt), "%8s", format_rate(r.rate).c_str());
        put(y, x_rate, rt, r.problem ? C_ERR : C_OK);
        draw_bar(y, x_bar, bar_w, r.rate / max_rate,
                 r.problem ? C_ERR : C_ACCENT);
        auto sp = sparkline(hist.series(s->id, r.name, spark_w), spark_w);
        put(y, x_bar + bar_w + 1, sp, r.problem ? C_ERR : C_SPARK);
      });
    }
    emit([&](int y) { (void)y; });

    emit([&](int y) {
      char t[64];
      std::snprintf(t, sizeof(t), "sockets  %zu", s->sockets.size());
      put(y, 1, t, C_TITLE, A_BOLD);
    });
    emit([&](int y) {
      put(y, 1,
          "proto  id     local                  remote                 "
          "state          rcv              snd",
          C_DIM);
    });
    if (s->sockets.empty()) {
      emit([&](int y) { put(y, 3, "(none)", C_DIM); });
    }
    for (const auto& sk : s->sockets) {
      bool tcp = sk.proto == "TCP";
      int col = tcp ? C_TCP : C_UDP;
      if (sk.curr_retrans || sk.total_retrans || sk.rcv_oflow_drop ||
          sk.rcv_mem_drop)
        col = C_ERR;
      emit([&](int y) {
        std::string st = sk.state;
        if (st == "UDP") st.clear();
        char rcv[48];
        char snd[48];
        if (tcp && sk.state == "LISTEN") {
          std::snprintf(rcv, sizeof(rcv), "listenq %llu/%llu",
                        static_cast<unsigned long long>(sk.listenq_n),
                        static_cast<unsigned long long>(sk.listenq_max));
          std::snprintf(snd, sizeof(snd), "acceptq %llu/%llu acc=%llu",
                        static_cast<unsigned long long>(sk.acceptq_n),
                        static_cast<unsigned long long>(sk.acceptq_max),
                        static_cast<unsigned long long>(sk.accepted));
        } else if (tcp) {
          std::snprintf(rcv, sizeof(rcv), "%sB q=%llu",
                        format_count(sk.rcv_bytes).c_str(),
                        static_cast<unsigned long long>(sk.rcv_q_pkts));
          std::snprintf(snd, sizeof(snd), "send=%s infl=%s",
                        format_count(sk.snd_send).c_str(),
                        format_count(sk.inflight).c_str());
        } else {
          std::snprintf(rcv, sizeof(rcv), "%s q=%llu",
                        format_count(sk.rcv_tot_pkts).c_str(),
                        static_cast<unsigned long long>(sk.rcv_q_pkts));
          std::snprintf(snd, sizeof(snd), "%s", format_count(sk.snd_ul).c_str());
        }
        char buf[320];
        std::snprintf(buf, sizeof(buf),
                      "%-4s  %-6d %-22s %-22s %-14s %-16s %s",
                      sk.proto.c_str(), sk.sock_id, sk.lcl.c_str(),
                      sk.rmt.c_str(), st.c_str(), rcv, snd);
        put(y, 1, buf, col);
        if (sk.rcv_oflow_drop || sk.rcv_mem_drop) {
          char d[40];
          std::snprintf(d, sizeof(d), "  DROP oflow=%llu mem=%llu",
                        static_cast<unsigned long long>(sk.rcv_oflow_drop),
                        static_cast<unsigned long long>(sk.rcv_mem_drop));
          put(y, std::min(cols - 28, 110), d, C_ERR);
        }
      });
      if (tcp && sk.state != "LISTEN") {
        emit([&](int y) {
          char buf[384];
          std::snprintf(
              buf, sizeof(buf),
              "         pkts %s  cwnd %s %s  ssthresh %s  mss %s  rto %s  "
              "retrans %s/%s  dupack %s  ooo %s  nagle %s",
              format_count(sk.rcv_tot_pkts).c_str(),
              format_count(sk.cwnd).c_str(),
              sk.cong.empty() ? "" : sk.cong.c_str(),
              format_count(sk.ssthresh).c_str(),
              format_count(sk.eff_mss).c_str(), format_count(sk.rto).c_str(),
              format_count(sk.curr_retrans).c_str(),
              format_count(sk.total_retrans).c_str(),
              format_count(sk.dupacks).c_str(),
              format_count(sk.ooo_pkts).c_str(),
              format_count(sk.nagle).c_str());
          int dcol = (sk.curr_retrans || sk.total_retrans || sk.ooo_pkts)
                         ? C_ERR
                         : C_DIM;
          put(y, 1, buf, dcol);
        });
        if (!sk.tcpflags.empty() || sk.local_peer >= 0) {
          emit([&](int y) {
            char buf[256];
            if (sk.local_peer >= 0)
              std::snprintf(buf, sizeof(buf), "         tcpflags %s  peer %d",
                            sk.tcpflags.c_str(), sk.local_peer);
            else
              std::snprintf(buf, sizeof(buf), "         tcpflags %s",
                            sk.tcpflags.c_str());
            put(y, 1, buf, C_DIM);
          });
        }
      }
    }
  }

  template <typename Emit>
  void draw_stats_doc(Emit emit, int cols) {
    if (stat_rows.empty() || stat_sel < 0 ||
        stat_sel >= static_cast<int>(stat_rows.size())) {
      emit([&](int y) { put(y, 2, "no counter selected", C_DIM); });
      return;
    }
    const StatRow& r = stat_rows[static_cast<size_t>(stat_sel)];
    emit([&](int y) {
      char buf[256];
      std::snprintf(buf, sizeof(buf), "%s  %s", r.section.c_str(),
                    r.name.c_str());
      put(y, 1, buf, C_TITLE, A_BOLD);
    });
    emit([&](int y) {
      char buf[80];
      std::snprintf(buf, sizeof(buf), "value %s   %s/s",
                    format_count(r.value).c_str(),
                    format_rate(r.rate).c_str());
      put(y, 1, buf, C_HEAD);
    });
    emit([&](int y) { put(y, 1, "live sampling paused", C_DIM); });
    emit([&](int y) { (void)y; });
    const char* desc = stat_description(r.name);
    if (!desc) {
      emit([&](int y) { put(y, 1, "no description for this counter", C_WARN); });
      return;
    }
    int wrap_w = std::max(16, cols - 2);
    for (const auto& L : wrap_text(desc, wrap_w)) {
      emit([&](int y) {
        if (L.empty()) return;
        put(y, 1, L, C_ACCENT);
      });
    }
  }

  template <typename Emit>
  void draw_stats(Emit emit, int cols) {
    const auto* s = current_stack();
    if (!s) {
      emit([&](int y) { put(y, 2, "no stack", C_DIM); });
      stat_rows.clear();
      return;
    }
    if (stat_doc_open) {
      draw_stats_doc(emit, cols);
      return;
    }
    if (s->id != stat_stack_id) {
      stat_sel = 0;
      stat_stack_id = s->id;
      stat_item_vy.clear();
    }

    stat_rows.clear();
    stat_rows.reserve(s->stat_order.size());
    std::string q = needle();
    for (const auto& name : s->stat_order) {
      uint64_t v = stat_of(*s, name);
      double r = hist.rate(s->id, name);
      if (hide_zero && v == 0 && r == 0) continue;
      std::string sec;
      auto it = s->stat_section.find(name);
      if (it != s->stat_section.end()) sec = it->second;
      const char* desc = stat_description(name);
      if (!q.empty() && !icase_has(name, q) && !icase_has(sec, q) &&
          !(desc && icase_has(desc, q)))
        continue;
      stat_rows.push_back({sec, name, v, r});
    }
    if (sort_mode == 0) {
      std::stable_sort(stat_rows.begin(), stat_rows.end(),
                       [](const StatRow& a, const StatRow& b) {
                         return a.rate > b.rate;
                       });
    } else if (sort_mode == 1) {
      std::stable_sort(stat_rows.begin(), stat_rows.end(),
                       [](const StatRow& a, const StatRow& b) {
                         return a.name < b.name;
                       });
    } else {
      std::stable_sort(stat_rows.begin(), stat_rows.end(),
                       [](const StatRow& a, const StatRow& b) {
                         return a.value > b.value;
                       });
    }
    if (stat_rows.empty())
      stat_sel = 0;
    else
      stat_sel = clampi(stat_sel, 0, static_cast<int>(stat_rows.size()) - 1);

    if (stat_sel < static_cast<int>(stat_item_vy.size())) {
      int vy = stat_item_vy[static_cast<size_t>(stat_sel)];
      if (vy < scroll)
        scroll = vy;
      else if (vy >= scroll + page_rows)
        scroll = vy - page_rows + 1;
    }

    emit([&](int y) {
      const char* sm =
          sort_mode == 0 ? "rate" : sort_mode == 1 ? "name" : "value";
      char buf[160];
      std::snprintf(buf, sizeof(buf),
                    "all counters  stack #%d  sort=%s  zeros %s  "
                    "(j/k select, Enter describe, t sort, z zeros)",
                    s->id, sm, hide_zero ? "hidden" : "shown");
      put(y, 1, buf, C_TITLE, A_BOLD);
    });
    const int sec_w = max_stat_section_width(*s);
    const int name_w = max_stat_name_width(*s);
    const int x_name = 2 + sec_w + 2;
    const int x_val = x_name + name_w + 2;
    const int x_rate = x_val + 10 + 2;
    const int x_spark = x_rate + 8 + 2;
    emit([&](int y) {
      put(y, 2, pad_right("section", sec_w), C_DIM);
      put(y, x_name, pad_right("counter", name_w), C_DIM);
      put(y, x_val, "     value", C_DIM);
      put(y, x_rate, "      /s", C_DIM);
      put(y, x_spark, "spark", C_DIM);
    });

    stat_item_vy.assign(stat_rows.size(), 0);
    int spark_w = clampi(cols - x_spark - 1, 8, 32);
    for (size_t i = 0; i < stat_rows.size(); ++i) {
      const auto& r = stat_rows[i];
      bool sel = static_cast<int>(i) == stat_sel;
      bool prob = is_problem_stat(r.name);
      emit([&](int y) {
        put(y, 0, sel ? ">" : " ", sel ? C_HL : C_DIM);
        int col = sel ? C_HL : (prob ? C_ERR : (r.rate > 0 ? C_HEAD : C_DIM));
        put(y, 2, pad_right(r.section, sec_w), sel ? C_HL : C_DIM,
            sel ? A_BOLD : 0);
        put(y, x_name, pad_right(r.name, name_w), col, sel ? A_BOLD : 0);
        char val[12];
        std::snprintf(val, sizeof(val), "%10s", format_count(r.value).c_str());
        put(y, x_val, val, sel ? C_HL : C_DIM, sel ? A_BOLD : 0);
        char rt[10];
        std::snprintf(rt, sizeof(rt), "%8s", format_rate(r.rate).c_str());
        put(y, x_rate, rt, sel ? C_HL : (prob ? C_ERR : C_OK),
            sel ? A_BOLD : 0);
        auto sp = sparkline(hist.series(s->id, r.name, spark_w), spark_w);
        put(y, x_spark, sp, sel ? C_HL : (prob ? C_ERR : C_SPARK));
      });
      stat_item_vy[i] = g_emit_vy;
    }
    if (stat_rows.empty()) {
      emit([&](int y) {
        if (!q.empty())
          put(y, 3, "no matches — Esc clears search", C_DIM);
        else
          put(y, 3, "(all zeros hidden — press z)", C_DIM);
      });
    }
  }

  static bool opt_is_zero(const std::string& v) {
    return v == "0" || v == "\"\"" || v.empty();
  }

  template <typename Emit>
  void emit_opt_doc(Emit emit, const OptDoc& d, int cols, int indent) {
    std::string meta;
    if (!d.scope.empty()) meta += d.scope;
    if (!d.def.empty()) {
      if (!meta.empty()) meta += "  ";
      meta += "default " + d.def;
    }
    if (!d.min.empty() || !d.max.empty()) {
      if (!meta.empty()) meta += "  ";
      meta += "range ";
      meta += d.min.empty() ? "?" : d.min;
      meta += "..";
      meta += d.max.empty() ? "?" : d.max;
    }
    if (!meta.empty()) {
      emit([&](int y) { put(y, indent, meta, C_DIM); });
    }
    int wrap_w = std::max(16, cols - indent - 1);
    for (const auto& L : wrap_text(d.description, wrap_w)) {
      emit([&](int y) {
        if (L.empty()) return;
        put(y, indent, L, C_ACCENT);
      });
    }
  }

  bool env_row_matches(const EnvRow& row, const std::string& q) const {
    if (q.empty()) return true;
    if (icase_has(row.name, q) || icase_has(row.value, q)) return true;
    auto it = docs.find(row.name);
    if (it == docs.end()) return false;
    return icase_has(it->second.description, q) ||
           icase_has(it->second.scope, q);
  }

  std::vector<EnvRow> collect_env_rows(const StackSnapshot& s,
                                       const std::string& q) const {
    std::vector<EnvRow> rows;
    for (const auto& pe : s.procs) {
      for (const auto& kv : pe.env) {
        EnvRow row{kv.first, kv.second, true};
        if (env_row_matches(row, q) || icase_has(pe.cmdline, q) ||
            icase_has(std::to_string(pe.pid), q))
          rows.push_back(std::move(row));
      }
    }
    for (const auto& kv : s.opts) {
      if (hide_zero && opt_is_zero(kv.second)) continue;
      EnvRow row{kv.first, kv.second, false};
      if (env_row_matches(row, q)) rows.push_back(std::move(row));
    }
    return rows;
  }

  template <typename Emit>
  void draw_env_doc(Emit emit, int cols) {
    if (env_rows.empty() || env_sel < 0 ||
        env_sel >= static_cast<int>(env_rows.size())) {
      emit([&](int y) { put(y, 2, "no variable selected", C_DIM); });
      return;
    }
    const EnvRow& row = env_rows[static_cast<size_t>(env_sel)];
    emit([&](int y) {
      char buf[256];
      std::snprintf(buf, sizeof(buf), "%s  =  %s", row.name.c_str(),
                    row.value.empty() ? "(empty)" : row.value.c_str());
      put(y, 1, buf, C_TITLE, A_BOLD);
    });
    emit([&](int y) {
      put(y, 1,
          row.proc ? "from process environment" : "from stack config opts",
          C_DIM);
    });
    emit([&](int y) { put(y, 1, "live sampling paused", C_DIM); });
    emit([&](int y) { (void)y; });
    auto it = docs.find(row.name);
    if (it == docs.end()) {
      emit([&](int y) {
        put(y, 1, "no onload_stackdump doc entry for this name", C_WARN);
      });
      if (!docs_status.empty())
        emit([&](int y) { put(y, 1, docs_status, C_DIM); });
      return;
    }
    emit_opt_doc(emit, it->second, cols, 1);
  }

  template <typename Emit>
  void draw_env(Emit emit, int cols) {
    const auto* s = current_stack();
    if (!s) {
      emit([&](int y) { put(y, 2, "no stack", C_DIM); });
      env_rows.clear();
      return;
    }
    if (env_doc_open) {
      draw_env_doc(emit, cols);
      return;
    }
    std::string q = needle();
    if (s->id != env_stack_id) {
      env_sel = 0;
      env_stack_id = s->id;
      env_item_vy.clear();
    }
    env_rows = collect_env_rows(*s, q);
    if (env_rows.empty())
      env_sel = 0;
    else
      env_sel = clampi(env_sel, 0, static_cast<int>(env_rows.size()) - 1);

    if (env_sel < static_cast<int>(env_item_vy.size())) {
      int vy = env_item_vy[static_cast<size_t>(env_sel)];
      if (vy < scroll)
        scroll = vy;
      else if (vy >= scroll + page_rows)
        scroll = vy - page_rows + 1;
    }

    emit([&](int y) {
      char buf[192];
      std::snprintf(buf, sizeof(buf),
                    "environment  stack #%d  %s  zeros %s  "
                    "(j/k select, Enter description, z zeros)",
                    s->id, s->name.empty() ? "-" : s->name.c_str(),
                    hide_zero ? "hidden" : "shown");
      put(y, 1, buf, C_TITLE, A_BOLD);
    });
    if (!docs_status.empty()) {
      emit([&](int y) { put(y, 1, docs_status, C_DIM); });
    }
    emit([&](int y) { (void)y; });

    env_item_vy.assign(env_rows.size(), 0);

    emit([&](int y) { put(y, 1, "process env  (EF_*, LD_PRELOAD, TP_LOG)", C_TITLE, A_BOLD); });
    bool any_proc = false;
    for (const auto& row : env_rows) {
      if (!row.proc) continue;
      any_proc = true;
      break;
    }
    if (!any_proc) {
      emit([&](int y) {
        put(y, 3,
            s->procs.empty()
                ? "(none in this dump — lots includes env of attached pids)"
                : (q.empty() ? "(no EF_/LD_PRELOAD/TP_LOG in environ)"
                             : "no matching process env"),
            C_DIM);
      });
    }
    int key_w = display_cols("key");
    for (const auto& row : env_rows)
      if (row.proc) key_w = std::max(key_w, display_cols(row.name));
    for (size_t i = 0; i < env_rows.size(); ++i) {
      const auto& row = env_rows[i];
      if (!row.proc) continue;
      bool sel = static_cast<int>(i) == env_sel;
      emit([&](int y) {
        put(y, 0, sel ? ">" : " ", sel ? C_HL : C_DIM);
        put(y, 2, pad_right(row.name, key_w), sel ? C_HL : C_HEAD,
            sel ? A_BOLD : 0);
        put(y, 2 + key_w + 2, row.value.empty() ? "(empty)" : row.value,
            sel ? C_HL : C_OK, sel ? A_BOLD : 0);
      });
      env_item_vy[i] = g_emit_vy;
    }
    emit([&](int y) { (void)y; });

    emit([&](int y) {
      put(y, 1, "stack options  (from config opts)", C_TITLE, A_BOLD);
    });
    int opt_w = display_cols("option");
    for (const auto& row : env_rows)
      if (!row.proc) opt_w = std::max(opt_w, display_cols(row.name));
    opt_w = std::min(opt_w, std::max(12, cols - 24));
    emit([&](int y) {
      put(y, 2, pad_right("option", opt_w), C_DIM);
      put(y, 2 + opt_w + 2, "value", C_DIM);
    });
    int shown_opts = 0;
    for (size_t i = 0; i < env_rows.size(); ++i) {
      const auto& row = env_rows[i];
      if (row.proc) continue;
      ++shown_opts;
      bool sel = static_cast<int>(i) == env_sel;
      bool changed = row.value.find("default:") != std::string::npos;
      emit([&](int y) {
        put(y, 0, sel ? ">" : " ", sel ? C_HL : C_DIM);
        put(y, 2, pad_right(row.name, opt_w),
            sel ? C_HL : (changed ? C_HEAD : C_DIM), sel ? A_BOLD : 0);
        put(y, 2 + opt_w + 2, row.value,
            sel ? C_HL : (changed ? C_OK : C_DIM), sel ? A_BOLD : 0);
      });
      env_item_vy[i] = g_emit_vy;
    }
    if (shown_opts == 0) {
      emit([&](int y) {
        if (!q.empty())
          put(y, 3, "no matching options", C_DIM);
        else if (s->opts.empty())
          put(y, 3, "(none)", C_DIM);
        else
          put(y, 3, "(all zeros hidden — press z)", C_DIM);
      });
    }
  }

  template <typename Emit>
  void draw_raw(Emit emit) {
    const auto* d = latest();
    if (!d) {
      emit([&](int y) { put(y, 2, "no dump yet", C_DIM); });
      return;
    }
    emit([&](int y) {
      put(y, 1, "raw onload_stackdump lots", C_TITLE, A_BOLD);
    });
    std::istringstream in(d->raw);
    std::string line;
    while (std::getline(in, line)) {
      emit([&](int y) { put(y, 0, line, C_DIM); });
    }
  }

  template <typename Emit>
  void draw_help(Emit emit, int /*cols*/) {
    const char* lines[] = {
        "onload lots TUI",
        "Launches  onload_stackdump lots  on an interval and graphs the",
        "per-stack dump: packet buffers, VI rings, counter rates, sockets.",
        "With --sudo only that command runs as root; this TUI does not.",
        "",
        "Keys",
        "  q            quit",
        "  Esc          quit (or close help / cancel load)",
        "  f            load a lots dump file  (empty path = live)",
        "  Tab          next stack",
        "  Shift-Tab, p previous stack",
        "  o            overview (all stacks as cards)",
        "  Enter        gauge / detail view for the selected stack",
        "  s            all statistics (scrollable)",
        "  e            process env and stack EF_* options",
        "  d            raw lots dump",
        "  z            show / hide zero counters",
        "  j/k          (env/stats) select item",
        "  Enter        (env/stats) show description",
        "  Esc          close description (or search / quit)",
        "  t            cycle sort (rate, name, value)",
        "  /            search (case-insensitive)",
        "  n / N        next / previous match",
        "  Esc          clear search (or quit if none)",
        "  space        pause / resume sampling",
        "  r            sample now",
        "  + / -        faster / slower interval",
        "  h/j/k/l      scroll left/down/up/right  (vi)",
        "  g            top of view     G  bottom of view",
        "  Ctrl-U       page up     Ctrl-D  page down",
        "  arrows       scroll      PgUp/PgDn  page",
        "  ?            this help",
        "",
        "Bars are filled from the latest snapshot. Sparklines and /s",
        "rates are deltas between consecutive lots samples.",
        "Drop / error counters render in red when non-zero.",
    };
    for (const char* L : lines) {
      emit([&](int y) {
        int col = (y == 3 || std::strcmp(L, "Keys") == 0 ||
                   std::strcmp(L, "onload lots TUI") == 0)
                      ? C_TITLE
                      : C_HEAD;
        if (L[0] == 0) col = C_DIM;
        put(y, 2, L, std::strcmp(L, "onload lots TUI") == 0 ? C_TITLE : C_HEAD);
        (void)col;
      });
    }
  }

  bool handle_scroll(int ch) {
    int page = std::max(1, page_rows);
    switch (ch) {
      case 'k':
      case KEY_UP:
        scroll = std::max(0, scroll - 1);
        return true;
      case 'j':
      case KEY_DOWN:
        scroll = std::min(max_scroll, scroll + 1);
        return true;
      case 'h':
      case KEY_LEFT:
        col_scroll = std::max(0, col_scroll - 1);
        return true;
      case 'l':
      case KEY_RIGHT:
        col_scroll = std::min(max_hscroll, col_scroll + 1);
        return true;
      case 21:  // Ctrl-U
      case KEY_PPAGE:
        scroll = std::max(0, scroll - page);
        return true;
      case 4:  // Ctrl-D
      case KEY_NPAGE:
        scroll = std::min(max_scroll, scroll + page);
        return true;
      case 'g':
      case KEY_HOME:
        scroll = 0;
        return true;
      case 'G':
      case KEY_END:
        scroll = max_scroll;
        return true;
      default:
        return false;
    }
  }

  void note_search_edit() {
    if (prompt == Prompt::Search) {
      search_hit = 0;
      search_jump = true;
    }
  }

  bool handle_prompt_key(int ch) {
    std::string& buf = edit_buf();
    auto clamp_cur = [&] {
      prompt_cur = clampi(prompt_cur, 0, static_cast<int>(buf.size()));
    };
    switch (ch) {
      case 27:
        if (prompt == Prompt::Search) search = search_saved;
        prompt = Prompt::None;
        return true;
      case '\n':
      case KEY_ENTER:
        if (prompt == Prompt::Search) {
          search = search_buf;
          search_jump = true;
          prompt = Prompt::None;
          if (search.empty()) last_error.clear();
        } else {
          prompt = Prompt::None;
          apply_lots_source(prompt_path);
        }
        return true;
      case KEY_BACKSPACE:
      case 127:
      case 8:
        if (prompt_cur > 0) {
          buf.erase(static_cast<size_t>(prompt_cur - 1), 1);
          --prompt_cur;
          note_search_edit();
        }
        return true;
      case KEY_DC:
        if (prompt_cur < static_cast<int>(buf.size())) {
          buf.erase(static_cast<size_t>(prompt_cur), 1);
          note_search_edit();
        }
        return true;
      case KEY_LEFT:
        if (prompt_cur > 0) --prompt_cur;
        return true;
      case KEY_RIGHT:
        if (prompt_cur < static_cast<int>(buf.size())) ++prompt_cur;
        return true;
      case KEY_HOME:
      case 1:  // Ctrl-A
        prompt_cur = 0;
        return true;
      case KEY_END:
      case 5:  // Ctrl-E
        prompt_cur = static_cast<int>(buf.size());
        return true;
      case 21:  // Ctrl-U  clear (readline/vim cmdline)
        buf.clear();
        prompt_cur = 0;
        note_search_edit();
        return true;
      case 23:  // Ctrl-W  delete word
        while (prompt_cur > 0 &&
               std::isspace(static_cast<unsigned char>(
                   buf[static_cast<size_t>(prompt_cur - 1)]))) {
          buf.erase(static_cast<size_t>(prompt_cur - 1), 1);
          --prompt_cur;
        }
        while (prompt_cur > 0 &&
               !std::isspace(static_cast<unsigned char>(
                   buf[static_cast<size_t>(prompt_cur - 1)]))) {
          buf.erase(static_cast<size_t>(prompt_cur - 1), 1);
          --prompt_cur;
        }
        note_search_edit();
        return true;
      default:
        if (ch >= 32 && ch < 127) {
          buf.insert(buf.begin() + prompt_cur, static_cast<char>(ch));
          ++prompt_cur;
          clamp_cur();
          note_search_edit();
        }
        return true;
    }
  }

  bool handle_key(int ch) {
    if (prompt != Prompt::None) return handle_prompt_key(ch);

    if (ch == '/') {
      begin_search_prompt();
      return true;
    }
    if (ch == 'n') {
      next_match(1);
      return true;
    }
    if (ch == 'N') {
      next_match(-1);
      return true;
    }
    if (ch == 27 && (env_doc_open || stat_doc_open)) {
      env_doc_open = false;
      stat_doc_open = false;
      scroll = 0;
      return true;
    }
    if (ch == 27 && !search.empty()) {
      search.clear();
      search_buf.clear();
      search_hits.clear();
      search_hit = 0;
      last_error.clear();
      return true;
    }

    auto list_nav = [&](int n, int& sel, bool& doc_open) -> bool {
      if (doc_open) {
        if (ch == '\n' || ch == KEY_ENTER) {
          doc_open = false;
          scroll = 0;
          return true;
        }
        return false;
      }
      int page = std::max(1, page_rows);
      switch (ch) {
        case 'j':
        case KEY_DOWN:
          if (n) sel = std::min(n - 1, sel + 1);
          return true;
        case 'k':
        case KEY_UP:
          sel = std::max(0, sel - 1);
          return true;
        case 4:
        case KEY_NPAGE:
          if (n) sel = std::min(n - 1, sel + page);
          return true;
        case 21:
        case KEY_PPAGE:
          sel = std::max(0, sel - page);
          return true;
        case 'g':
        case KEY_HOME:
          sel = 0;
          return true;
        case 'G':
        case KEY_END:
          if (n) sel = n - 1;
          return true;
        case '\n':
        case KEY_ENTER:
        case 'i':
          if (n) {
            doc_open = true;
            scroll = 0;
          }
          return true;
        default:
          return false;
      }
    };
    if (view == View::Env &&
        list_nav(static_cast<int>(env_rows.size()), env_sel, env_doc_open))
      return true;
    if (view == View::Stats &&
        list_nav(static_cast<int>(stat_rows.size()), stat_sel, stat_doc_open))
      return true;

    if (handle_scroll(ch)) return true;

    if (view == View::Help) {
      if (ch == 'q' || ch == 'Q') return false;
      if (ch != ERR) {
        view = prev_view;
        scroll = 0;
        col_scroll = 0;
      }
      return true;
    }
    switch (ch) {
      case 'q':
      case 'Q':
        return false;
      case 27:
        return false;
      case 'f':
      case 'F':
        begin_load_prompt();
        break;
      case '?':
        prev_view = view;
        view = View::Help;
        scroll = 0;
        col_scroll = 0;
        break;
      case 'o':
      case 'O':
        view = View::Overview;
        env_doc_open = false;
        stat_doc_open = false;
        scroll = 0;
        col_scroll = 0;
        break;
      case '\n':
      case KEY_ENTER:
        view = View::Detail;
        env_doc_open = false;
        stat_doc_open = false;
        scroll = 0;
        col_scroll = 0;
        break;
      case 's':
      case 'S':
        view = View::Stats;
        env_doc_open = false;
        stat_doc_open = false;
        scroll = 0;
        col_scroll = 0;
        break;
      case 'e':
      case 'E':
        view = View::Env;
        env_doc_open = false;
        stat_doc_open = false;
        scroll = 0;
        col_scroll = 0;
        break;
      case 'd':
      case 'D':
        view = View::Raw;
        env_doc_open = false;
        stat_doc_open = false;
        scroll = 0;
        col_scroll = 0;
        break;
      case ' ':
        paused = !paused;
        break;
      case 'r':
      case 'R':
        if (!(env_doc_open || stat_doc_open)) refresh_now();
        break;
      case 'z':
      case 'Z':
        hide_zero = !hide_zero;
        break;
      case 't':
        sort_mode = (sort_mode + 1) % 3;
        break;
      case '+':
      case '=':
        cfg.interval_sec = std::max(0.2, cfg.interval_sec - 0.2);
        break;
      case '-':
      case '_':
        cfg.interval_sec = std::min(10.0, cfg.interval_sec + 0.2);
        break;
      case '\t':
        if (latest() && !latest()->stacks.empty()) {
          stack_idx = (stack_idx + 1) % static_cast<int>(latest()->stacks.size());
          scroll = 0;
        }
        break;
      case KEY_BTAB:
      case 'p':
      case 'P':
        if (latest() && !latest()->stacks.empty()) {
          int n = static_cast<int>(latest()->stacks.size());
          stack_idx = (stack_idx + n - 1) % n;
          scroll = 0;
        }
        break;
      case KEY_RESIZE:
        break;
      default:
        break;
    }
    return true;
  }

  int run() {
    setlocale(LC_ALL, "");
    const char* cs = nl_langinfo(CODESET);
    g_utf8 = cs && std::strcmp(cs, "UTF-8") == 0;

    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    {
      auto dr = collect_docs(cfg);
      docs = parse_docs(dr.output);
      if (docs.empty()) {
        docs_status = dr.error.empty() ? "onload_stackdump doc: no EF_ entries"
                                       : dr.error;
      } else {
        docs_status = std::to_string(docs.size()) + " EF_ docs from " +
                      (cfg.docs_file.empty() ? cfg.cmd + " doc" : cfg.docs_file);
      }
    }

    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    nodelay(stdscr, TRUE);
    curs_set(0);
    set_escdelay(25);
    init_colors();

    refresh_now();
    auto next = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(
                    static_cast<int>(cfg.interval_sec * 1000));

    bool running = true;
    while (running && !g_stop) {
      auto now = std::chrono::steady_clock::now();
      bool live = cfg.file.empty();
      bool reading_doc = env_doc_open || stat_doc_open;
      if (!paused && live && !reading_doc && now >= next) {
        refresh_now();
        next = now + std::chrono::milliseconds(
                         static_cast<int>(cfg.interval_sec * 1000));
      }

      draw();

      int ch = getch();
      if (ch != ERR) {
        running = handle_key(ch);
      } else {
        napms(30);
      }
    }

    endwin();
    wipe_secret(cfg.sudo_password);
    return 0;
  }
};

}  // namespace

int run_tui(const Config& cfg) {
  App app;
  app.cfg = cfg;
  if (!cfg.file.empty()) app.view = View::Detail;
  return app.run();
}

void print_snapshot(const DumpSnapshot& dump, const History* hist) {
  if (!dump.error.empty() && dump.stacks.empty()) {
    std::cerr << dump.error << "\n";
    return;
  }
  if (dump.stacks.empty()) {
    std::cout << "no Onload stacks\n";
    return;
  }
  for (const auto& s : dump.stacks) {
    std::cout << "stack " << s.id << "  name=" << s.name
              << "  lock=" << s.lock_state << "  age=" << s.age_secs << "s"
              << "  pids=" << join_pids(s.pids) << "\n";
    std::cout << "  pkt_bufs alloc=" << s.pkt.alloc << "/" << s.pkt.max
              << " free=" << s.pkt.free << " rx=" << s.pkt.rx
              << " tx=" << s.pkt.tx << "\n";
    for (const auto& vi : s.vis) {
      std::cout << "  vi" << vi.intf << " " << vi.dev
                << "  rxq=" << vi.rxq_level << "/" << vi.rxq_cap
                << "  txq=" << vi.txq_level << "/" << vi.txq_cap
                << "  tot_pkts=" << vi.tx_tot_pkts << "\n";
    }
    for (const auto& sk : s.sockets) {
      std::cout << "  " << sk.proto << " " << sk.stack_id << ":" << sk.sock_id
                << "  " << sk.lcl << " -> " << sk.rmt;
      if (!sk.state.empty() && sk.state != sk.proto) std::cout << "  " << sk.state;
      if (sk.proto == "TCP" && sk.state == "LISTEN") {
        std::cout << "  listenq=" << sk.listenq_n << "/" << sk.listenq_max
                  << "  acceptq=" << sk.acceptq_n << "/" << sk.acceptq_max
                  << "  accepted=" << sk.accepted;
      } else if (sk.proto == "TCP") {
        std::cout << "  rcv_bytes=" << sk.rcv_bytes
                  << "  rcv_pkts=" << sk.rcv_tot_pkts
                  << "  q=" << sk.rcv_q_pkts << "  send=" << sk.snd_send
                  << "  inflight=" << sk.inflight << "  cwnd=" << sk.cwnd;
        if (!sk.cong.empty()) std::cout << " " << sk.cong;
        std::cout << "  retrans=" << sk.curr_retrans << "/" << sk.total_retrans
                  << "  nagle=" << sk.nagle;
      } else {
        std::cout << "  rcv=" << sk.rcv_tot_pkts << " snd=" << sk.snd_ul;
      }
      std::cout << "\n";
    }
    const char* show[] = {"rx_evs", "tx_evs", "k_polls", "u_polls",
                          "interrupts", "pio_pkts", "udp_in_dgrams",
                          "udp_out_dgrams", "tcp_in_segs", "tcp_out_segs",
                          "tcp_curr_estab", "tcp_retran_segs"};
    for (const char* n : show) {
      if (s.stats.count(n) == 0) continue;
      std::cout << "  " << n << "=" << stat_of(s, n);
      if (hist) std::cout << "  " << format_rate(hist->rate(s.id, n)) << "/s";
      std::cout << "\n";
    }
    std::cout << "  counters=" << s.stats.size() << "\n";
    for (const auto& pe : s.procs) {
      std::cout << "  pid " << pe.pid << "  " << pe.cmdline << "\n";
      for (const auto& kv : pe.env)
        std::cout << "    " << kv.first << "=" << kv.second << "\n";
    }
    int nopt = 0;
    for (const auto& kv : s.opts) {
      if (kv.second == "0" || kv.second == "\"\"" || kv.second.empty()) continue;
      std::cout << "  " << kv.first << "=" << kv.second << "\n";
      ++nopt;
    }
    if (!s.opts.empty())
      std::cout << "  options=" << s.opts.size() << " nonzero=" << nopt << "\n";
  }
}

}  // namespace lots
