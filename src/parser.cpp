#include "parser.hpp"

#include <cctype>
#include <cstdlib>
#include <functional>
#include <regex>
#include <sstream>

namespace lots {
namespace {

std::string trim(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

bool looks_hex(const std::string& s) {
  bool digit = false;
  bool hexalpha = false;
  for (char c : s) {
    unsigned char u = static_cast<unsigned char>(c);
    if (std::isdigit(u))
      digit = true;
    else if ((u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F'))
      hexalpha = true;
    else
      break;
  }
  return digit && hexalpha;
}

uint64_t parse_u64(const std::string& raw) {
  if (raw.empty() || raw[0] == '-') return 0;
  std::string s = raw;
  int base = 10;
  if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    base = 16;
    s = s.substr(2);
  } else if (looks_hex(s)) {
    base = 16;
  }
  char* end = nullptr;
  unsigned long long v = std::strtoull(s.c_str(), &end, base);
  return static_cast<uint64_t>(v);
}

void for_each_kv(const std::string& line,
                 const std::function<void(const std::string&, const std::string&)>&
                     fn) {
  static const std::regex re(R"(([A-Za-z_][A-Za-z0-9_]*)=(\S+))");
  auto begin = std::sregex_iterator(line.begin(), line.end(), re);
  auto end = std::sregex_iterator();
  for (auto it = begin; it != end; ++it) {
    fn((*it)[1].str(), (*it)[2].str());
  }
}

StackSnapshot* find_or_add(DumpSnapshot& dump, int id) {
  for (auto& s : dump.stacks) {
    if (s.id == id) return &s;
  }
  StackSnapshot s;
  s.id = id;
  dump.stacks.push_back(std::move(s));
  return &dump.stacks.back();
}

void add_stat(StackSnapshot& st, const std::string& section,
              const std::string& name, uint64_t value) {
  if (st.stats.find(name) == st.stats.end()) st.stat_order.push_back(name);
  st.stats[name] = value;
  st.stat_section[name] = section;
}

void apply_pkt(PktBufs& p, const std::string& k, uint64_t v) {
  if (k == "max")
    p.max = v;
  else if (k == "alloc")
    p.alloc = v;
  else if (k == "free")
    p.free = v;
  else if (k == "async")
    p.async = v;
  else if (k == "rx")
    p.rx = v;
  else if (k == "rx_ring")
    p.rx_ring = v;
  else if (k == "rx_queued")
    p.rx_queued = v;
  else if (k == "pressure_pool")
    p.pressure_pool = v;
  else if (k == "tx")
    p.tx = v;
  else if (k == "tx_ring")
    p.tx_ring = v;
  else if (k == "tx_oflow")
    p.tx_oflow = v;
  else if (k == "in_loopback")
    p.in_loopback = v;
  else if (k == "in_sock")
    p.in_sock = v;
  else if (k == "rx_reserved")
    p.rx_reserved = v;
}

}  // namespace

DumpSnapshot parse_lots(const std::string& text) {
  DumpSnapshot dump;
  dump.raw = text;
  dump.t = std::chrono::steady_clock::now();

  StackSnapshot* cur = nullptr;
  ViInfo* cur_vi = nullptr;
  SocketInfo* cur_sock = nullptr;
  std::string section;
  enum class Mode { None, Dump, Socket, Stats, Opts, Other };
  Mode mode = Mode::None;

  std::istringstream in(text);
  std::string line;
  static const std::regex re_dump(
      R"(ci_netif_dump_to_logger:\s+stack=(\d+)\s+name=(\S+))");
  static const std::regex re_vi(
      R"(ci_netif_dump_vi:\s+stack=(\d+)\s+intf=(\d+)\s+dev=(\S+)\s+hw=(\S+))");
  static const std::regex re_sock(
      R"(^(UDP|TCP|PIPE)\s+(\d+):(\d+)\s+lcl=(\S+)\s+rmt=(\S+)\s*(.*)$)");
  static const std::regex re_stats(
      R"(^-+ (ci_\w+_stats):\s+(\d+)\s+-*)");
  static const std::regex re_stat_line(R"(^(\w+):\s+(-?\d+)\s*$)");
  static const std::regex re_opt(
      R"(^\s*(EF_\w+|NDEBUG):\s+(\S+))");
  static const std::regex re_ctime(
      R"(creation_time=([0-9-]+ [0-9:]+)\s+\(delta=(\d+)secs\))");
  static const std::regex re_onload(
      R"(Onload\s+(\S+)\s+(\S+)\s+(\S+))");
  static const std::regex re_pids(R"(^pids:\s*(.*)$)");
  static const std::regex re_header(R"(^-+ ([a-zA-Z0-9_ ]+?)\s*-*$)");

  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    std::smatch m;

    if (std::regex_search(line, m, re_dump)) {
      int id = std::stoi(m[1].str());
      cur = find_or_add(dump, id);
      cur->name = m[2].str();
      cur_vi = nullptr;
      cur_sock = nullptr;
      mode = Mode::Dump;
      section.clear();
      continue;
    }
    if (std::regex_search(line, m, re_vi)) {
      int id = std::stoi(m[1].str());
      cur = find_or_add(dump, id);
      ViInfo vi;
      vi.intf = std::stoi(m[2].str());
      vi.dev = m[3].str();
      vi.hw = m[4].str();
      cur->vis.push_back(std::move(vi));
      cur_vi = &cur->vis.back();
      cur_sock = nullptr;
      mode = Mode::Dump;
      continue;
    }
    if (std::regex_search(line, m, re_stats)) {
      int id = std::stoi(m[2].str());
      cur = find_or_add(dump, id);
      section = m[1].str();
      mode = Mode::Stats;
      cur_vi = nullptr;
      cur_sock = nullptr;
      continue;
    }
    if (std::regex_search(line, m, re_sock)) {
      if (!cur) cur = find_or_add(dump, std::stoi(m[2].str()));
      SocketInfo s;
      s.proto = m[1].str();
      s.stack_id = std::stoi(m[2].str());
      s.sock_id = std::stoi(m[3].str());
      s.lcl = m[4].str();
      s.rmt = m[5].str();
      s.state = trim(m[6].str());
      cur->sockets.push_back(std::move(s));
      cur_sock = &cur->sockets.back();
      mode = Mode::Socket;
      continue;
    }
    if (line.find("config opts") != std::string::npos &&
        line.find("-----") != std::string::npos) {
      mode = Mode::Opts;
      cur_sock = nullptr;
      cur_vi = nullptr;
      continue;
    }
    if (std::regex_search(line, m, re_header)) {
      std::string h = trim(m[1].str());
      if (h == "sockets") {
        mode = Mode::Socket;
        cur_sock = nullptr;
      } else if (h == "stack time" || h == "process env") {
        mode = Mode::Other;
        cur_sock = nullptr;
        cur_vi = nullptr;
      }
      continue;
    }

    if (mode == Mode::Stats && std::regex_match(line, m, re_stat_line) && cur) {
      add_stat(*cur, section, m[1].str(), parse_u64(m[2].str()));
      continue;
    }
    if (mode == Mode::Opts && std::regex_search(line, m, re_opt) && cur) {
      cur->opts[m[1].str()] = m[2].str();
      continue;
    }

    if (std::regex_search(line, m, re_ctime) && cur) {
      cur->creation_time = m[1].str();
      cur->age_secs = std::stoi(m[2].str());
    }
    if (std::regex_search(line, m, re_onload) && cur) {
      cur->onload_ver = m[1].str() + " " + m[2].str() + " " + m[3].str();
    }
    if (std::regex_search(line, m, re_pids) && cur) {
      std::stringstream ss(m[1].str());
      std::string tok;
      while (std::getline(ss, tok, ',')) {
        tok = trim(tok);
        if (!tok.empty()) cur->pids.push_back(std::stoi(tok));
      }
    }

    if (!cur) continue;

    if (line.find("lock=") != std::string::npos &&
        line.find("nics=") != std::string::npos) {
      if (line.find("UNLOCKED") != std::string::npos)
        cur->lock_state = "UNLOCKED";
      else if (line.find("LOCKED") != std::string::npos)
        cur->lock_state = "LOCKED";
    }

    for_each_kv(line, [&](const std::string& k, const std::string& rawv) {
      uint64_t v = parse_u64(rawv);
      if (line.find("pkt_bufs:") != std::string::npos) {
        apply_pkt(cur->pkt, k, v);
        return;
      }
      if (line.find("sock_bufs:") != std::string::npos) {
        if (k == "max") cur->sock_max = v;
        if (k == "n_allocated") cur->sock_alloc = v;
        if (k == "free") cur->sock_free = v;
        return;
      }
      if (k == "uid") cur->uid = static_cast<int>(v);
      if (k == "pid" && line.find("Onload") != std::string::npos)
        cur->pid = static_cast<int>(v);
      if (k == "nics") cur->nics = static_cast<int>(v);
      if (k == "primed") cur->primed = static_cast<int>(v);
      if (k == "lock" && line.find("nics=") != std::string::npos) cur->lock = v;

      if (cur_vi) {
        if (k == "vi") cur_vi->vi = static_cast<int>(v);
        if (k == "channel") cur_vi->channel = static_cast<int>(v);
        if (line.find("evq:") != std::string::npos) {
          if (k == "cap") cur_vi->evq_cap = v;
          if (k == "current") cur_vi->evq_current = v;
        }
        if (line.find("rxq:") != std::string::npos) {
          if (k == "cap") cur_vi->rxq_cap = v;
          if (k == "lim") cur_vi->rxq_lim = v;
          if (k == "spc") cur_vi->rxq_spc = v;
          if (k == "level") cur_vi->rxq_level = v;
        }
        if (line.find("txq:") != std::string::npos) {
          if (k == "cap") cur_vi->txq_cap = v;
          if (k == "lim") cur_vi->txq_lim = v;
          if (k == "spc") cur_vi->txq_spc = v;
          if (k == "level") cur_vi->txq_level = v;
          if (k == "pkts") cur_vi->txq_pkts = v;
          if (k == "oflow_pkts") cur_vi->txq_oflow = v;
          if (k == "tot_pkts") cur_vi->tx_tot_pkts = v;
        }
      }

      if (cur_sock) {
        if (k == "q_pkts") cur_sock->rcv_q_pkts = v;
        if (k == "tot_pkts") cur_sock->rcv_tot_pkts = v;
        if (k == "oflow_drop") cur_sock->rcv_oflow_drop = v;
        if (k == "mem_drop") cur_sock->rcv_mem_drop = v;
        if (k == "ul") cur_sock->snd_ul = v;
        if (k == "os" && line.find("snd:") != std::string::npos)
          cur_sock->snd_os = v;
      }
    });

    if (cur_sock && line.find("flags:") != std::string::npos) {
      auto pos = line.find("flags:");
      cur_sock->flags = trim(line.substr(pos + 6));
    }
  }

  return dump;
}

}  // namespace lots
