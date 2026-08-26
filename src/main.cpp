#include "collector.hpp"
#include "parser.hpp"
#include "stat_docs.hpp"
#include "tui.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/stat.h>

namespace {

void usage(const char* argv0) {
  std::cerr
      << "usage: " << argv0 << " [options] [stack-id...]\n"
      << "\n"
      << "  Launch onload_stackdump lots and graph statistics by stack.\n"
      << "  A saved lots dump can be given with -f or as a positional path.\n"
      << "\n"
      << "options:\n"
      << "  -n, --interval SEC   refresh interval (default 1.0)\n"
      << "  -c, --cmd PATH       onload_stackdump binary\n"
      << "  -s, --sudo           run onload_stackdump via sudo (not the TUI)\n"
      << "  -f, --file PATH      parse a saved lots dump (no launch)\n"
      << "      --docs PATH      parse a saved onload_stackdump doc file\n"
      << "      --once           print a parsed snapshot and exit\n"
      << "      --self-test      parse testdata and check invariants\n"
      << "  -h, --help           this help\n"
      << "\n"
      << "keys: q quit  / search  n/N  hjkl g/G  f load  e env  ? help\n";
}

bool is_regular_file(const std::string& path) {
  struct stat st;
  return ::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int self_test(const std::string& path) {
  lots::Config cfg;
  cfg.file = path;
  auto cr = lots::collect_lots(cfg);
  if (!cr.error.empty()) {
    std::cerr << "self-test: " << cr.error << "\n";
    return 1;
  }
  auto dump = lots::parse_lots(cr.output);
  int fail = 0;
  auto expect = [&](bool ok, const char* msg) {
    if (!ok) {
      std::cerr << "FAIL " << msg << "\n";
      ++fail;
    }
  };
  expect(!dump.stacks.empty(), "parsed at least one stack");

  const lots::StackSnapshot* udp = nullptr;
  const lots::StackSnapshot* tcp = nullptr;
  for (const auto& s : dump.stacks) {
    for (const auto& sk : s.sockets) {
      if (sk.proto == "UDP" && !udp) udp = &s;
      if (sk.proto == "TCP" && !tcp) tcp = &s;
    }
  }

  if (udp) {
    expect(udp->id == 2, "udp stack id 2");
    expect(udp->name == "mcast-udp-u1000", "udp stack name");
    expect(udp->pkt.max == 32768, "pkt max 32768");
    expect(udp->pkt.alloc > 0, "pkt alloc > 0");
    expect(udp->vis.size() == 2, "two VIs");
    expect(udp->sockets.size() == 2, "two udp sockets");
    expect(udp->stats.count("tx_evs") == 1, "tx_evs present");
    expect(udp->stats.count("udp_out_dgrams") == 1, "udp_out_dgrams present");
    expect(udp->lock_state == "UNLOCKED", "unlocked");
    expect(!udp->pids.empty(), "pids parsed");
    expect(udp->vis[0].rxq_cap == 511, "rxq cap");
    expect(udp->sockets[0].proto == "UDP", "udp socket");
    expect(udp->procs.size() == 2, "two process env blocks");
    expect(udp->procs[0].cmdline.find("mcast-server") != std::string::npos,
           "server cmdline");
    expect(!udp->procs[0].env.empty(), "server env");
    expect(udp->procs[0].env[0].first == "LD_PRELOAD", "LD_PRELOAD key");
    expect(udp->opts.count("EF_INT_DRIVEN") == 1, "EF_INT_DRIVEN opt");
  }

  if (tcp) {
    expect(tcp->id == 7, "tcp stack id 7");
    expect(tcp->name == "ucast-tcp-u1000", "tcp stack name");
    expect(tcp->sockets.size() >= 3, "listen + established sockets");
    expect(tcp->stats.count("tcp_in_segs") == 1, "tcp_in_segs present");
    expect(tcp->stats.at("tcp_in_segs") == 606, "tcp_in_segs 606");
    expect(tcp->lock_state == "UNLOCKED", "tcp unlocked");
    const lots::SocketInfo* listen = nullptr;
    const lots::SocketInfo* recv = nullptr;
    const lots::SocketInfo* send = nullptr;
    for (const auto& sk : tcp->sockets) {
      expect(sk.proto == "TCP", "tcp proto");
      if (sk.state == "LISTEN") listen = &sk;
      if (sk.sock_id == 2042) recv = &sk;
      if (sk.sock_id == 2041) send = &sk;
    }
    expect(listen != nullptr, "LISTEN socket");
    if (listen) {
      expect(listen->listenq_n == 1, "listenq n");
      expect(listen->listenq_max == 1024, "listenq max");
      expect(listen->acceptq_max == 128, "acceptq max");
      expect(listen->accepted == 2, "accepted 2");
    }
    expect(recv != nullptr, "recv established socket");
    if (recv) {
      expect(recv->state == "ESTABLISHED", "recv ESTABLISHED");
      expect(recv->rcv_bytes == 18855, "rcv bytes");
      expect(recv->rcv_tot_pkts == 0x12e, "rcv tot_pkts hex 12e");
      expect(recv->rcv_q_pkts == 2, "rcv q_pkts 2+0");
      expect(recv->cwnd == 3320, "recv cwnd not overwritten by limited");
      expect(recv->nagle == 0, "recv nagle 0");
      expect(recv->ssthresh == 262140, "ssthresh");
      expect(recv->eff_mss == 1660, "eff_mss");
      expect(recv->rto == 924, "rto");
      expect(recv->curr_retrans == 1, "curr_retrans");
      expect(recv->total_retrans == 4, "total_retrans");
      expect(recv->dupacks == 2, "dupacks");
      expect(recv->ooo_pkts == 3, "ooo_pkts");
      expect(recv->cong == "Open", "cong Open");
      expect(recv->tcpflags.find("ESTAB") != std::string::npos, "tcpflags ESTAB");
      expect(recv->local_peer == 2041, "local_peer");
      expect(recv->flags.find("OS_BACKED") != std::string::npos, "OS_BACKED flags");
    }
    expect(send != nullptr, "send established socket");
    if (send) {
      expect(send->snd_send == 1234, "send queue bytes");
      expect(send->snd_send_pkts == 2, "send queue pkts");
      expect(send->inflight == 4096, "inflight bytes");
      expect(send->inflight_pkts == 3, "inflight pkts");
      expect(send->bytes_acked == 18855, "bytes_acked");
      expect(send->cwnd == 3320, "send cwnd");
      expect(send->nagle == 7, "nagle from limited line");
      expect(send->tcpflags.find("PASSIVE") != std::string::npos, "PASSIVE");
    }
    expect(tcp->procs.size() == 2, "tcp process env");
    expect(tcp->procs[0].env.size() >= 1, "client env");
    bool saw_name = false;
    for (const auto& kv : tcp->procs[0].env)
      if (kv.first == "EF_NAME" && kv.second == "ucast-tcp") saw_name = true;
    expect(saw_name, "EF_NAME=ucast-tcp");
    expect(tcp->opts.count("EF_TCP_SERVER_LOOPBACK") == 1, "loopback opt");
    expect(tcp->opts.at("EF_TCP_SERVER_LOOPBACK").find("1") == 0,
           "loopback 1");
  }

  if (!udp && !tcp) {
    expect(false, "parsed UDP or TCP sockets");
  }

  {
    std::ifstream in("testdata/docs.sample");
    expect((bool)in, "testdata/docs.sample");
    if (in) {
      std::ostringstream ss;
      ss << in.rdbuf();
      auto d = lots::parse_docs(ss.str());
      expect(d.size() == 4, "four doc entries");
      expect(d.count("EF_CTPIO") == 1, "EF_CTPIO doc");
      if (d.count("EF_CTPIO")) {
        expect(d["EF_CTPIO"].scope == "per-stack", "ctpio scope");
        expect(d["EF_CTPIO"].def == "1", "ctpio default");
        expect(d["EF_CTPIO"].min == "0", "ctpio min");
        expect(d["EF_CTPIO"].max == "2", "ctpio max");
        expect(d["EF_CTPIO"].description.find("CTPIO") != std::string::npos,
               "ctpio description");
      }
      expect(d.count("EF_CLUSTER_IGNORE") == 1, "cluster ignore doc");
      if (d.count("EF_CLUSTER_IGNORE")) {
        expect(d["EF_CLUSTER_IGNORE"].description.find("deprecated") !=
                   std::string::npos,
               "description may start with EF_");
      }
    }
  }

  {
    expect(lots::stat_description_count() >= 400, "hardcoded stat docs");
    const char* kp = lots::stat_description("k_polls");
    expect(kp && std::string(kp).find("event queue") != std::string::npos,
           "k_polls description");
    const char* te = lots::stat_description("TCP_ESTABLISHED");
    expect(te && std::string(te).find("established") != std::string::npos,
           "TCP_ESTABLISHED description");
    const char* longn =
        lots::stat_description("tcp_shared_local_ports_skipped_in_use");
    expect(longn != nullptr, "longest counter has a description");
  }

  if (!dump.stacks.empty()) {
    const auto& s = dump.stacks[0];
    std::cout << "self-test ok  stacks=" << dump.stacks.size()
              << " stats=" << s.stats.size() << " vis=" << s.vis.size()
              << " socks=" << s.sockets.size() << "\n";
  }
  return fail ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
  lots::Config cfg;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    auto need = [&](const char* opt) -> const char* {
      if (i + 1 >= argc) {
        std::cerr << opt << " requires an argument\n";
        std::exit(2);
      }
      return argv[++i];
    };
    if (a == "-h" || a == "--help") {
      usage(argv[0]);
      return 0;
    } else if (a == "-n" || a == "--interval") {
      cfg.interval_sec = std::atof(need(a.c_str()));
      if (cfg.interval_sec < 0.2) cfg.interval_sec = 0.2;
      if (cfg.interval_sec > 30) cfg.interval_sec = 30;
    } else if (a == "-c" || a == "--cmd") {
      cfg.cmd = need(a.c_str());
    } else if (a == "-f" || a == "--file") {
      cfg.file = need(a.c_str());
    } else if (a == "--docs") {
      cfg.docs_file = need(a.c_str());
    } else if (a == "-s" || a == "--sudo") {
      cfg.sudo = true;
    } else if (a == "--once") {
      cfg.once = true;
    } else if (a == "--self-test") {
      cfg.self_test = true;
    } else if (a == "--") {
      for (++i; i < argc; ++i) cfg.stacks.push_back(argv[i]);
    } else if (!a.empty() && a[0] == '-') {
      std::cerr << "unknown option: " << a << "\n";
      usage(argv[0]);
      return 2;
    } else {
      if (cfg.file.empty() && is_regular_file(a))
        cfg.file = a;
      else
        cfg.stacks.push_back(a);
    }
  }

  if (cfg.self_test) {
    std::string path = cfg.file.empty() ? "testdata/lots.sample" : cfg.file;
    return self_test(path);
  }

  if (cfg.sudo && !(cfg.once && !cfg.file.empty())) {
    std::string err;
    if (!lots::prepare_sudo(cfg, &err)) {
      std::cerr << err << "\n";
      lots::wipe_secret(cfg.sudo_password);
      return 1;
    }
  }

  int rc = 0;
  if (cfg.once) {
    auto cr = lots::collect_lots(cfg);
    auto dump = lots::parse_lots(cr.output);
    dump.status = cr.status;
    dump.collect_ms = cr.elapsed_ms;
    dump.error = cr.error;
    if (dump.error.empty() && dump.stacks.empty() && !cr.output.empty()) {
      std::string msg = cr.output;
      if (msg.find("No such stack") != std::string::npos ||
          msg.find("error") != std::string::npos)
        dump.error = msg.substr(0, msg.find('\n'));
    }
    lots::print_snapshot(dump);
    rc = dump.stacks.empty() ? 1 : 0;
  } else {
    rc = lots::run_tui(cfg);
  }
  lots::wipe_secret(cfg.sudo_password);
  return rc;
}
