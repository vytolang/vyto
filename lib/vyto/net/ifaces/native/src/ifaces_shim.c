/* vyto/net/ifaces native backing — the machine's network adapters.

   One call, vif_list(buf, cap), writes one line per adapter:

       name \t kind \t up \t ipv4 \t prefix \t driver \n

   and returns the length it needed (which may exceed cap: the Vyto side then
   asks again with a bigger buffer), or -1 on failure. `kind` is one of
   ethernet, wifi, mobile, loopback, other. `ipv4`/`prefix` are "" / -1 when
   the adapter has no IPv4 address; an adapter with several is listed once,
   with its first. Tabs and newlines in names are replaced by spaces, so the
   line format cannot be broken by an adapter's friendly name.

   vytoc compiles every C file under native/src for every target with no per-file
   filter, so the file is bracketed three ways: a freestanding stub, Win32,
   POSIX.

   Win32: iphlpapi is looked up at run time (LoadLibrary + GetProcAddress), as
   vyto/os does for advapi32, so the package adds nothing to the link line and
   nothing to a Windows 7 audit. GetAdaptersAddresses and OnLinkPrefixLength
   are both there from Vista. */

#ifdef VT_NO_LIBC
/* Freestanding: no OS to ask. Every symbol kept so an importer still links;
   an empty list, as a machine with no adapters would give. No #include. */
int vif_list(char *buf, int cap) {
    if (cap > 0) buf[0] = 0;
    return 0;
}

#elif defined(_WIN32)
/* OnLinkPrefixLength is a Vista field: the headers hide it below 0x0600 */
#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "vyto_win.h" /* vt_utf8_from_w */

typedef ULONG (WINAPI *vif_GetAdaptersAddresses)(ULONG, ULONG, PVOID, PIP_ADAPTER_ADDRESSES, PULONG);

/* Append a field to buf at *n, counting what would not fit; a tab or newline
   inside it becomes a space. vif_raw appends the separators themselves. */
static void vif_add(char *buf, int cap, int *n, const char *s, int clean) {
    for (; *s; s++) {
        char c = *s;
        if (clean && (c == '\t' || c == '\n' || c == '\r')) c = ' ';
        if (*n < cap - 1) buf[*n] = c;
        (*n)++;
    }
    if (cap > 0) buf[*n < cap - 1 ? *n : cap - 1] = 0;
}
static void vif_put(char *buf, int cap, int *n, const char *s) { vif_add(buf, cap, n, s, 1); }
static void vif_raw(char *buf, int cap, int *n, const char *s) { vif_add(buf, cap, n, s, 0); }

static void vif_put_w(char *buf, int cap, int *n, const WCHAR *w) {
    char *u = w ? vt_utf8_from_w(w) : NULL;
    vif_put(buf, cap, n, u ? u : "");
    free(u);
}

/* Contains, ignoring ASCII case. */
static int vif_has(const char *s, const char *needle) {
    size_t ln = strlen(needle);
    for (; *s; s++) {
        size_t i = 0;
        while (i < ln && s[i] && ((s[i] | 32) == (needle[i] | 32))) i++;
        if (i == ln) return 1;
    }
    return 0;
}

int vif_list(char *buf, int cap) {
    if (cap > 0) buf[0] = 0;
    HMODULE ip = LoadLibraryW(L"iphlpapi.dll");
    if (!ip) return -1;
    vif_GetAdaptersAddresses gaa = (vif_GetAdaptersAddresses)(void *)GetProcAddress(ip, "GetAdaptersAddresses");
    if (!gaa) { FreeLibrary(ip); return -1; }
    ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG sz = 16 * 1024;
    IP_ADAPTER_ADDRESSES *aa = NULL;
    ULONG r = ERROR_BUFFER_OVERFLOW;
    for (int tries = 0; tries < 3 && r == ERROR_BUFFER_OVERFLOW; tries++) {
        free(aa);
        aa = (IP_ADAPTER_ADDRESSES *)malloc(sz);
        if (!aa) { FreeLibrary(ip); return -1; }
        r = gaa(AF_UNSPEC, flags, NULL, aa, &sz);
    }
    if (r != NO_ERROR) { free(aa); FreeLibrary(ip); return r == ERROR_NO_DATA ? 0 : -1; }
    int n = 0;
    for (IP_ADAPTER_ADDRESSES *a = aa; a; a = a->Next) {
        char *desc = a->Description ? vt_utf8_from_w(a->Description) : NULL;
        const char *kind = "other";
        switch (a->IfType) {
        case IF_TYPE_ETHERNET_CSMACD: kind = "ethernet"; break;
        case IF_TYPE_IEEE80211: kind = "wifi"; break;
        case 243: case 244: /* IF_TYPE_WWANPP, IF_TYPE_WWANPP2 */
        case IF_TYPE_PPP: kind = "mobile"; break;
        case IF_TYPE_SOFTWARE_LOOPBACK: kind = "loopback"; break;
        default: break;
        }
        /* A USB modem or a tethered phone shows up as an Ethernet adapter
           (RNDIS / NCM); its description gives it away. */
        if (desc && strcmp(kind, "ethernet") == 0 &&
            (vif_has(desc, "Remote NDIS") || vif_has(desc, "Mobile") || vif_has(desc, "NCM"))) {
            kind = "mobile";
        }
        char addr[INET_ADDRSTRLEN] = "";
        int prefix = -1;
        for (IP_ADAPTER_UNICAST_ADDRESS *u = a->FirstUnicastAddress; u; u = u->Next) {
            struct sockaddr *sa = u->Address.lpSockaddr;
            if (!sa || sa->sa_family != AF_INET) continue;
            unsigned char *b = (unsigned char *)&((struct sockaddr_in *)sa)->sin_addr;
            snprintf(addr, sizeof addr, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            prefix = (int)u->OnLinkPrefixLength;
            break;
        }
        char num[48];
        vif_put_w(buf, cap, &n, a->FriendlyName);
        vif_raw(buf, cap, &n, "\t");
        vif_put(buf, cap, &n, kind);
        vif_raw(buf, cap, &n, a->OperStatus == IfOperStatusUp ? "\t1\t" : "\t0\t");
        vif_put(buf, cap, &n, addr);
        snprintf(num, sizeof num, "\t%d\t", prefix);
        vif_raw(buf, cap, &n, num);
        vif_put(buf, cap, &n, desc ? desc : "");
        free(desc);
        if (n < cap - 1) buf[n] = '\n';
        n++;
        if (cap > 0) buf[n < cap - 1 ? n : cap - 1] = 0;
    }
    free(aa);
    FreeLibrary(ip);
    return n;
}

#else
#include <stdint.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Append a field to buf at *n, counting what would not fit; a tab or newline
   inside it becomes a space. vif_raw appends the separators themselves. */
static void vif_add(char *buf, int cap, int *n, const char *s, int clean) {
    for (; *s; s++) {
        char c = *s;
        if (clean && (c == '\t' || c == '\n' || c == '\r')) c = ' ';
        if (*n < cap - 1) buf[*n] = c;
        (*n)++;
    }
    if (cap > 0) buf[*n < cap - 1 ? *n : cap - 1] = 0;
}
static void vif_put(char *buf, int cap, int *n, const char *s) { vif_add(buf, cap, n, s, 1); }
static void vif_raw(char *buf, int cap, int *n, const char *s) { vif_add(buf, cap, n, s, 0); }

static int vif_exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

/* /sys/class/net/<name>/<file>, first line, into out. 0 when missing. */
static int vif_sys(const char *name, const char *file, char *out, size_t cap) {
    char p[256];
    snprintf(p, sizeof p, "/sys/class/net/%s/%s", name, file);
    FILE *f = fopen(p, "r");
    if (!f) { out[0] = 0; return 0; }
    if (!fgets(out, (int)cap, f)) out[0] = 0;
    fclose(f);
    size_t l = strlen(out);
    while (l > 0 && (out[l - 1] == '\n' || out[l - 1] == ' ')) out[--l] = 0;
    return 1;
}

/* The kernel driver bound to the adapter: the basename of device/driver. */
static void vif_driver(const char *name, char *out, size_t cap) {
    char p[256], t[512];
    out[0] = 0;
    snprintf(p, sizeof p, "/sys/class/net/%s/device/driver", name);
    ssize_t l = readlink(p, t, sizeof t - 1);
    if (l <= 0) return;
    t[l] = 0;
    const char *b = strrchr(t, '/');
    snprintf(out, cap, "%s", b ? b + 1 : t);
}

static const char *vif_kind(const char *name, unsigned flags, const char *driver) {
    char p[256], v[256];
    if (flags & IFF_LOOPBACK) return "loopback";
    snprintf(p, sizeof p, "/sys/class/net/%s/wireless", name);
    if (vif_exists(p)) return "wifi";
    snprintf(p, sizeof p, "/sys/class/net/%s/phy80211", name);
    if (vif_exists(p)) return "wifi";
    /* uevent carries DEVTYPE=wwan / wlan when the driver says so */
    snprintf(p, sizeof p, "/sys/class/net/%s/uevent", name);
    FILE *f = fopen(p, "r");
    if (f) {
        const char *k = NULL;
        while (fgets(v, sizeof v, f)) {
            if (strncmp(v, "DEVTYPE=wwan", 12) == 0) k = "mobile";
            else if (strncmp(v, "DEVTYPE=wlan", 12) == 0) k = "wifi";
        }
        fclose(f);
        if (k) return k;
    }
    /* USB modems and tethered phones that present as Ethernet */
    static const char *modems[] = { "cdc_ether", "rndis_host", "cdc_ncm", "huawei_cdc_ncm",
                                    "qmi_wwan", "cdc_mbim", "ipheth", "sierra_net" };
    for (size_t i = 0; i < sizeof modems / sizeof modems[0]; i++)
        if (strcmp(driver, modems[i]) == 0) return "mobile";
    if (vif_sys(name, "type", v, sizeof v)) {
        int t = atoi(v);
        if (t == 512) return "mobile";       /* ARPHRD_PPP: a dial-up 3G dongle */
        if (t == 1) return "ethernet";       /* ARPHRD_ETHER */
        return "other";
    }
    return "other";
}

static int vif_prefix(const struct sockaddr *m) {
    if (!m || m->sa_family != AF_INET) return -1;
    uint32_t v = ntohl(((const struct sockaddr_in *)m)->sin_addr.s_addr);
    int p = 0;
    while (v & 0x80000000u) { p++; v <<= 1; }
    return p;
}

int vif_list(char *buf, int cap) {
    if (cap > 0) buf[0] = 0;
    struct ifaddrs *ifs;
    if (getifaddrs(&ifs) != 0) return -1;
    int n = 0;
    for (struct ifaddrs *i = ifs; i; i = i->ifa_next) {
        if (!i->ifa_name) continue;
        /* once per name: the first entry for it stands for the adapter */
        int seen = 0;
        for (struct ifaddrs *j = ifs; j != i; j = j->ifa_next)
            if (j->ifa_name && strcmp(j->ifa_name, i->ifa_name) == 0) { seen = 1; break; }
        if (seen) continue;
        char addr[INET_ADDRSTRLEN] = "";
        int prefix = -1;
        unsigned flags = i->ifa_flags;
        for (struct ifaddrs *j = i; j; j = j->ifa_next) {
            if (!j->ifa_name || strcmp(j->ifa_name, i->ifa_name) != 0) continue;
            flags |= j->ifa_flags;
            if (addr[0] || !j->ifa_addr || j->ifa_addr->sa_family != AF_INET) continue;
            inet_ntop(AF_INET, &((struct sockaddr_in *)j->ifa_addr)->sin_addr, addr, sizeof addr);
            prefix = vif_prefix(j->ifa_netmask);
        }
        char driver[128], num[48];
        vif_driver(i->ifa_name, driver, sizeof driver);
        vif_put(buf, cap, &n, i->ifa_name);
        vif_raw(buf, cap, &n, "\t");
        vif_put(buf, cap, &n, vif_kind(i->ifa_name, flags, driver));
        vif_raw(buf, cap, &n, (flags & IFF_UP) && (flags & IFF_RUNNING) ? "\t1\t" : "\t0\t");
        vif_put(buf, cap, &n, addr);
        snprintf(num, sizeof num, "\t%d\t", prefix);
        vif_raw(buf, cap, &n, num);
        vif_put(buf, cap, &n, driver);
        if (n < cap - 1) buf[n] = '\n';
        n++;
        if (cap > 0) buf[n < cap - 1 ? n : cap - 1] = 0;
    }
    freeifaddrs(ifs);
    return n;
}
#endif
