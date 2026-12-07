// CLI frontend for the KestrelOS Slipstream message bus.

#include <kestrel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLIP_REPLY_BUF 2048

static void usage(void) {
  puts("usage:");
  puts("  slip ls [-r]");
  puts("  slip send [-t text|krec|json|cmd] <svc> <verb> [payload]");
  puts("  slip call [-t text|krec|json|cmd] [-T ms] <svc> <verb> [payload]");
  puts("  slip echo <svc> [max_msgs]");
  puts("  slip selftest");
}

static uint32_t parse_kind(const char* s) {
  if (!strcmp(s, "text")) return K_SLIP_TEXT;
  if (!strcmp(s, "krec")) return K_SLIP_KREC;
  if (!strcmp(s, "json")) return K_SLIP_JSON;
  if (!strcmp(s, "cmd")) return K_SLIP_CMD;
  return 0;
}

static const char* kind_name(uint32_t kind) {
  switch (kind) {
    case K_SLIP_TEXT:
      return "text";
    case K_SLIP_KREC:
      return "krec";
    case K_SLIP_JSON:
      return "json";
    case K_SLIP_BIN:
      return "bin";
    case K_SLIP_CMD:
      return "cmd";
    case K_SLIP_REPLY:
      return "reply";
    default:
      return "?";
  }
}

static int cmd_ls(int raw) {
  struct k_slip_port_info info;
  int index = 0;

  if (raw)
    puts(
        "@krec handle:hex name:str schema:str owner_pid:int uid:int queued:int "
        "rx:int tx:int drops:int");
  else
    puts(
        "HANDLE     NAME                                             OWNER  Q  "
        "RX  TX  DROPS");
  while (slip_list(index, &info) == 0) {
    if (raw) {
      char schema[K_SLIP_SCHEMA_MAX];
      snprintf(schema, sizeof(schema), "%s",
               info.schema[0] ? info.schema : "-");
      for (unsigned j = 0; schema[j]; j++)
        if (schema[j] == ' ' || schema[j] == '\t' || schema[j] == '\n' ||
            schema[j] == '\r')
          schema[j] = '_';
      printf("0x%x\t%s\t%s\t%d\t%u\t%u\t%u\t%u\t%u\n", info.handle, info.name,
             schema, info.owner_pid, info.owner_uid, info.queued, info.rx_msgs,
             info.tx_msgs, info.drops);
    } else
      printf("0x%x %s %d %u %u %u %u\n", info.handle, info.name, info.owner_pid,
             info.queued, info.rx_msgs, info.tx_msgs, info.drops);
    index++;
  }
  return 0;
}

static int send_message(int argc, char* argv[], int is_call) {
  uint32_t kind = K_SLIP_TEXT;
  uint32_t timeout = 1000;
  const char *svc = 0, *verb = 0, *payload = "";
  int pos = 0;

  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "-t") && i + 1 < argc) {
      kind = parse_kind(argv[++i]);
      if (!kind) {
        printf("slip: unknown type %s\n", argv[i]);
        return 1;
      }
    } else if (is_call && !strcmp(argv[i], "-T") && i + 1 < argc) {
      timeout = (uint32_t)atoi(argv[++i]);
    } else if (pos == 0) {
      svc = argv[i];
      pos++;
    } else if (pos == 1) {
      verb = argv[i];
      pos++;
    } else if (pos == 2) {
      payload = argv[i];
      pos++;
    } else {
      usage();
      return 1;
    }
  }
  if (!svc || !verb) {
    usage();
    return 1;
  }

  int h = slip_connect(svc);
  if (h < 0) {
    printf("slip: cannot connect %s\n", svc);
    return 1;
  }
  uint32_t len = (uint32_t)strlen(payload);
  long rc;
  if (is_call) {
    static char reply[SLIP_REPLY_BUF + 1];
    struct k_slip_msg meta;
    memset(&meta, 0, sizeof(meta));
    rc = slip_call(h, kind, verb, payload, len, reply, SLIP_REPLY_BUF, timeout,
                   &meta);
    if (rc >= 0) {
      reply[rc] = 0;
      printf("reply id=%u from=%d type=%s verb=%s bytes=%ld\n%s\n", meta.msg_id,
             meta.sender_pid, kind_name(meta.kind), meta.verb, rc, reply);
    }
  } else {
    rc = slip_send(h, kind, verb, payload, len);
    if (rc >= 0) printf("sent id=%ld bytes=%u\n", rc, len);
  }
  slip_close(h);
  if (rc == -2) {
    puts(is_call ? "slip: timeout" : "slip: queue full");
    return 2;
  }
  if (rc < 0) {
    puts(is_call ? "slip: call failed" : "slip: send failed");
    return 1;
  }
  return 0;
}

static int cmd_echo(const char* svc, int max_msgs) {
  int h = slip_bind(svc, "@krec echo:str", K_SLIP_FLAG_PUBLIC);
  int done = 0;

  if (h < 0) {
    printf("slip: cannot bind %s\n", svc);
    return 1;
  }
  while (done < max_msgs) {
    static char buf[SLIP_REPLY_BUF + 1];
    static char reply[SLIP_REPLY_BUF + 16];
    struct k_slip_msg meta;
    long n = slip_recv(h, buf, SLIP_REPLY_BUF, 1000, &meta);

    if (n == -2) continue;
    if (n < 0) break;
    buf[n] = 0;
    if (!meta.reply_handle) {
      done++;
      continue;
    }
    snprintf(reply, sizeof(reply), "echo:%s", buf);
    if (slip_send((int)meta.reply_handle, K_SLIP_REPLY, "ok", reply,
                  (uint32_t)strlen(reply)) < 0) {
      slip_close(h);
      puts("slip: echo reply failed");
      return 1;
    }
    done++;
  }
  slip_close(h);
  return 0;
}

static int expect(int cond, const char* what) {
  if (!cond) printf("slip selftest: FAIL %s\n", what);
  return cond;
}

static int selftest(void) {
  const char* svc = "svc/selftest-local";
  int owner = slip_bind(svc, "@krec echo:str", K_SLIP_FLAG_PUBLIC);
  int conn, fresh, child, ok = 1;
  char buf[128];
  struct k_slip_msg meta;

  if (!expect(owner > 0, "bind")) return 1;
  conn = slip_connect(svc);
  ok &= expect(conn > 0, "connect");
  ok &= expect(slip_send(conn, K_SLIP_TEXT, "ping", "hello", 5) > 0, "send");
  memset(&meta, 0, sizeof(meta));
  memset(buf, 0, sizeof(buf));
  ok &=
      expect(slip_recv(owner, buf, sizeof(buf) - 1, 1000, &meta) == 5, "recv");
  ok &= expect(!strcmp(buf, "hello") && !strcmp(meta.verb, "ping"), "payload");
  ok &= expect(slip_close(owner) == 0, "owner close");
  fresh = slip_bind(svc, "", K_SLIP_FLAG_PUBLIC);
  ok &= expect(fresh > 0 && fresh != owner, "rebind generation");
  ok &= expect(slip_send(owner, K_SLIP_TEXT, "stale", "x", 1) == -1,
               "stale handle rejected");
  if (fresh > 0) slip_close(fresh);
  if (!ok) return 1;

  {
    char* args[] = {"slip", "echo", "svc/selftest", "1", 0};
    child = spawn("/bin/slip", args);
  }
  if (!expect(child > 0, "spawn echo")) return 1;
  conn = -1;
  for (int i = 0; i < 100 && conn < 0; i++) {
    conn = slip_connect("svc/selftest");
    if (conn < 0) sleep_ms(10);
  }
  if (!expect(conn > 0, "connect echo")) {
    waitpid(child);
    return 1;
  }
  {
    char reply[SLIP_REPLY_BUF + 1];
    memset(reply, 0, sizeof(reply));
    memset(&meta, 0, sizeof(meta));
    ok &= expect(slip_call(conn, K_SLIP_TEXT, "ping", "hello", 5, reply,
                           SLIP_REPLY_BUF, 2000, &meta) == 10,
                 "anonymous reply slip_call");
    ok &= expect(!strcmp(reply, "echo:hello") && !strcmp(meta.verb, "ok") &&
                     meta.kind == K_SLIP_REPLY,
                 "reply payload");
  }
  slip_close(conn);
  ok &= expect(waitpid(child) == 0, "echo child exit");
  if (!ok) return 1;
  puts("SLIPSTREAM SELFTEST OK");
  return 0;
}

int main(int argc, char* argv[]) {
  if (argc < 2) {
    usage();
    return 1;
  }
  if (!strcmp(argv[1], "ls") || !strcmp(argv[1], "list")) {
    int raw = argc > 2 && !strcmp(argv[2], "-r");
    return cmd_ls(raw);
  }
  if (!strcmp(argv[1], "send")) return send_message(argc, argv, 0);
  if (!strcmp(argv[1], "call")) return send_message(argc, argv, 1);
  if (!strcmp(argv[1], "echo")) {
    int max_msgs = 16;
    if (argc < 3) {
      usage();
      return 1;
    }
    if (argc > 3) max_msgs = atoi(argv[3]);
    if (max_msgs <= 0) max_msgs = 1;
    return cmd_echo(argv[2], max_msgs);
  }
  if (!strcmp(argv[1], "selftest")) return selftest();
  usage();
  return 1;
}
