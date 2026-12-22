/* =============================================================================
 *  LINUX SYSTEM ADMINISTRATION AND PROCESS MANAGEMENT TOOLKIT  (Operating Systems)
 *  Build: g++ -Wall -o toolkit main.cpp        Run: ./toolkit
 *
 *  0 Helpers | 1 System Info | 2 Process Monitoring | 3 File Management
 *  4 fork()  | 5 exec()      | 6 Termination/Sync   | 7 Permissions
 *  8 Advanced features + Integration Challenge | main() menu
 *
 *  Modules 4-6 call fork/exec/wait/waitpid/exit DIRECTLY (never through system()).
 *  File operations are confined to the working directory; every action is logged.
 * ============================================================================= */
#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>
#include <functional>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <cerrno>
#include <climits>
#include <ctime>
#include <csignal>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <pwd.h>
#include <grp.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>
#include <sys/statvfs.h>
using namespace std;

static string g_work;                         // absolute path of the project folder
static int g_log = -1;                        // fd of toolkit_log.txt
static const char *LOG_FILE = "toolkit_log.txt", *BACKUP_DIR = "backup";

/* ============================ SECTION 0: HELPERS ============================ */
static string trim(const string &s) {
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == string::npos ? "" : s.substr(a, b - a + 1);
}
static string nowStr(const char *fmt = "%Y-%m-%d %H:%M:%S", time_t t = time(nullptr)) {
    struct tm tmv; char buf[64];
    localtime_r(&t, &tmv); strftime(buf, sizeof buf, fmt, &tmv);
    return buf;
}
static void put(int fd, const string &s) { ssize_t r = write(fd, s.c_str(), s.size()); (void)r; }
/* Execution log: unbuffered write() on an O_APPEND fd, safe to use around fork(). */
static void logOp(const string &m) { if (g_log >= 0) put(g_log, "[" + nowStr() + "] " + m + "\n"); }
static void say(const string &s) { cout << s << endl; }
static void err(const string &s) { cout << "Error: " << s << endl; }
static string hdr(const string &t) { return "\n-------- " + t + " --------"; }

static string readLine(const string &prompt) {            // EOF (Ctrl+D) exits cleanly
    cout << prompt << flush;
    string s;
    if (!getline(cin, s)) { say("\nInput closed (EOF). Exiting."); logOp("Toolkit exited (EOF)"); exit(0); }
    return trim(s);
}
static bool parseLong(const string &s, long &v) {        // strict: rejects "", "12ab", overflow
    char *e = nullptr; errno = 0;
    if (s.empty()) return false;
    v = strtol(s.c_str(), &e, 10);
    return *e == '\0' && errno != ERANGE;
}
static int readChoice(const string &prompt, int lo, int hi) {   // -1 = invalid (message shown)
    long v;
    if (!parseLong(readLine(prompt), v)) { cout << "Invalid input! Enter a NUMBER between " << lo << " and " << hi << "." << endl; return -1; }
    if (v < lo || v > hi) { cout << "Invalid choice! Choose between " << lo << " and " << hi << "." << endl; return -1; }
    return (int)v;
}
static long readNumber(const string &prompt, long lo, long hi) {  // re-asks until valid
    long v;
    while (true) {
        if (!parseLong(readLine(prompt), v)) say("Invalid input! Please enter a number.");
        else if (v < lo || v > hi) cout << "Out of range! Enter " << lo << " to " << hi << "." << endl;
        else return v;
    }
}
static bool confirm(const string &prompt) {
    while (true) {
        string s = readLine(prompt);
        if (s == "y" || s == "Y") return true;
        if (s == "n" || s == "N") return false;
        say("Please answer y or n.");
    }
}

/* Generic menu: shows numbered items + a final Back/Exit entry, returns on Back. */
typedef function<void()> Action;
typedef vector<pair<string, Action> > Menu;
static void runMenu(const string &banner, const Menu &items, const string &back, const string &prompt = "Enter choice: ") {
    int n = (int)items.size() + 1;
    while (true) {
        say(banner);
        for (int i = 0; i < n - 1; i++) cout << i + 1 << ". " << items[i].first << endl;
        cout << n << ". " << back << endl;
        int c = readChoice(prompt, 1, n);
        if (c == n) return;
        if (c > 0) items[c - 1].second();
    }
}

static string runCmd(const string &cmd) {                 // capture output of a Linux command
    string out; char buf[512];
    FILE *fp = popen(cmd.c_str(), "r");
    if (!fp) return "";
    while (fgets(buf, sizeof buf, fp)) out += buf;
    pclose(fp);
    return out;
}

/* ---- path safety: only relative paths that stay inside the working directory ---- */
static bool isInside(const string &p) { return p == g_work || p.compare(0, g_work.size() + 1, g_work + "/") == 0; }
static bool validatePath(const string &p, string &e) {
    if (p.empty()) { e = "Name cannot be empty."; return false; }
    if (p.size() > 200) { e = "Name is too long."; return false; }
    if (p[0] == '/') { e = "Absolute paths are not allowed (working directory only)."; return false; }
    for (size_t i = 0; i < p.size(); i++)
        if (!(isalnum((unsigned char)p[i]) || strchr("._-/", p[i]))) { e = "Only letters, digits, '.', '_', '-' and '/' are allowed."; return false; }
    stringstream ss(p); string c;
    while (getline(ss, c, '/')) if (c == "..") { e = "'..' is not allowed (working directory only)."; return false; }
    char rp[PATH_MAX];
    size_t sl = p.find_last_of('/');
    string parent = sl == string::npos || sl == 0 ? "." : p.substr(0, sl);
    if ((realpath(p.c_str(), rp) || realpath(parent.c_str(), rp)) && !isInside(rp)) { e = "Path resolves outside the working directory."; return false; }
    return true;
}
static string getPath(const string &prompt) {            // "" means invalid (message already shown)
    string p = readLine(prompt), e;
    if (!validatePath(p, e)) { err(e); return ""; }
    return p;
}
static string baseName(const string &p) { size_t s = p.find_last_of('/'); return s == string::npos ? p : p.substr(s + 1); }
static string modeStr(mode_t m) {                        // "-rwxr-xr-x"
    string s(10, '-');
    s[0] = S_ISDIR(m) ? 'd' : S_ISLNK(m) ? 'l' : '-';
    static const mode_t bits[9] = {S_IRUSR, S_IWUSR, S_IXUSR, S_IRGRP, S_IWGRP, S_IXGRP, S_IROTH, S_IWOTH, S_IXOTH};
    for (int i = 0; i < 9; i++) if (m & bits[i]) s[i + 1] = "rwxrwxrwx"[i];
    return s;
}
static string octStr(mode_t m) { char b[16]; snprintf(b, sizeof b, "%03o", (unsigned)(m & 0777)); return b; }

/* Copy with read()/write(); never overwrites (duplicate names); dst may be a directory. */
static bool copyFile(const string &src, const string &dst, string &e, string &target) {
    struct stat st, dt;
    if (stat(src.c_str(), &st) != 0) { e = "Source file not found: " + src; return false; }
    if (!S_ISREG(st.st_mode)) { e = "Source is not a regular file: " + src; return false; }
    target = (stat(dst.c_str(), &dt) == 0 && S_ISDIR(dt.st_mode)) ? dst + "/" + baseName(src) : dst;
    int in = open(src.c_str(), O_RDONLY);
    if (in < 0) { e = string("Cannot open source: ") + strerror(errno); return false; }
    int out = open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL, st.st_mode & 0777);
    if (out < 0) {
        e = errno == EEXIST ? "Destination already exists (duplicate name): " + target : string("Cannot create destination: ") + strerror(errno);
        close(in); return false;
    }
    char buf[4096]; ssize_t n; bool ok = true;
    while (ok && (n = read(in, buf, sizeof buf)) > 0)
        for (ssize_t off = 0, w; off < n && ok; off += w) if ((w = write(out, buf + off, n - off)) < 0) ok = false;
    if (n < 0) ok = false;
    if (!ok) e = string("I/O error while copying: ") + strerror(errno);
    close(in); close(out);
    if (!ok) unlink(target.c_str());
    return ok;
}

/* ---- /proc readers (nothing is hardcoded) ---- */
static char procState(pid_t pid) {                       // R S D Z T ..., or 0 if the process is gone
    ifstream f("/proc/" + to_string(pid) + "/stat"); string l;
    if (!getline(f, l)) return 0;
    size_t p = l.rfind(')');
    return (p == string::npos || p + 2 >= l.size()) ? 0 : l[p + 2];
}
static string procName(pid_t pid) { ifstream f("/proc/" + to_string(pid) + "/comm"); string s; getline(f, s); return s; }
static string stateText(char c) {
    switch (c) {
        case 'R': return "Running"; case 'S': return "Sleeping"; case 'D': return "Disk sleep";
        case 'Z': return "Zombie (defunct)"; case 'T': return "Stopped"; case 'I': return "Idle";
        default: return "Unknown";
    }
}
static string stateOf(pid_t p) { char s = procState(p); return s ? string(1, s) + " - " + stateText(s) : "gone (entry removed)"; }
static string describeStatus(int st) {                   // result of wait()/waitpid()
    ostringstream o;
    if (WIFEXITED(st)) o << "exited normally, exit code " << WEXITSTATUS(st);
    else if (WIFSIGNALED(st)) o << "killed by signal " << WTERMSIG(st) << " (" << strsignal(WTERMSIG(st)) << ")";
    else o << "unknown status " << st;
    return o.str();
}

/* fork() wrapper: the CHILD runs body() then calls exit(code); the PARENT gets the child PID. */
static pid_t spawn(const function<int()> &body) {
    cout << flush;                                        // avoid duplicated stdio buffers after fork
    pid_t p = fork();
    if (p == 0) { int c = body(); cout << flush; exit(c); }
    if (p < 0) err(string("fork() failed: ") + strerror(errno));
    return p;
}

struct Usage { double total, used; int pct; bool ok; };
static Usage memUsage() {
    Usage u = {0, 0, 0, false};
    ifstream f("/proc/meminfo"); string l, k; long long v, tot = -1, av = -1;
    while (getline(f, l)) { istringstream is(l); if (is >> k >> v) { if (k == "MemTotal:") tot = v; else if (k == "MemAvailable:") av = v; } }
    if (tot > 0 && av >= 0) { u.total = tot / 1048576.0; u.used = (tot - av) / 1048576.0; u.pct = (int)((tot - av) * 100 / tot); u.ok = true; }
    return u;
}
static Usage diskUsage() {                                // same maths as df
    Usage u = {0, 0, 0, false}; struct statvfs sv;
    if (statvfs("/", &sv) == 0) {
        double fr = sv.f_frsize, used = (sv.f_blocks - sv.f_bfree) * fr, avail = sv.f_bavail * fr;
        u.total = sv.f_blocks * fr / 1073741824.0; u.used = used / 1073741824.0;
        u.pct = used + avail > 0 ? (int)(used * 100 / (used + avail) + 0.5) : 0; u.ok = true;
    }
    return u;
}
static string gb(double v) { char b[32]; snprintf(b, sizeof b, "%.1f GB", v); return b; }
static string usageStr(const Usage &u) { return u.ok ? gb(u.used) + " used of " + gb(u.total) + " (" + to_string(u.pct) + "%)" : "unavailable"; }
static string uptimeStr() {
    ifstream f("/proc/uptime"); double up = 0;
    if (!(f >> up)) return "unknown";
    long s = (long)up; ostringstream o;
    if (s / 86400) o << s / 86400 << " day(s), ";
    o << s % 86400 / 3600 << " hour(s), " << s % 3600 / 60 << " minute(s)";
    return o.str();
}
static string cpuModel() {
    string o = trim(runCmd("lscpu 2>/dev/null | grep -m1 'Model name'"));
    size_t p = o.find(':');
    if (p != string::npos) return trim(o.substr(p + 1));
    ifstream f("/proc/cpuinfo"); string l;
    while (getline(f, l)) if (l.compare(0, 10, "model name") == 0 && (p = l.find(':')) != string::npos) return trim(l.substr(p + 1));
    return "Unknown";
}
static string cpuStr() { return cpuModel() + " (" + to_string(sysconf(_SC_NPROCESSORS_ONLN)) + " core(s))"; }
static string userName() { struct passwd *pw = getpwuid(geteuid()); return pw ? pw->pw_name : "unknown"; }
static string osName() {
    string pretty, k; ifstream f("/etc/os-release"); string l; struct utsname u;
    while (getline(f, l)) if (l.compare(0, 12, "PRETTY_NAME=") == 0) { pretty = l.substr(12); pretty.erase(remove(pretty.begin(), pretty.end(), '"'), pretty.end()); }
    if (uname(&u) == 0) k = string(u.sysname) + " " + u.release + ", " + u.machine;
    return pretty.empty() ? k : pretty + " (" + k + ")";
}
static string hostName() { char h[256] = "unknown"; gethostname(h, sizeof h); return h; }

/* ===================== MODULE 1: SYSTEM INFORMATION ======================== */
static void systemInformation() {
    say(hdr("SYSTEM INFORMATION"));
    cout << "Username: " << userName() << "\nHostname: " << hostName() << "\nOperating System: " << osName()
         << "\nCurrent Date and Time: " << nowStr("%A, %d %B %Y  %H:%M:%S") << "\nCPU Information: " << cpuStr()
         << "\nMemory Usage: " << usageStr(memUsage()) << "\nDisk Usage: " << usageStr(diskUsage()) << " on /"
         << "\nSystem Uptime: " << uptimeStr() << endl;
    cout << "\n--- free -h ---\n" << runCmd("free -h 2>/dev/null") << "--- df -h / ---\n" << runCmd("df -h / 2>/dev/null");
    say("\nSystem information displayed successfully!");
    logOp("Module 1: displayed system information");
}

/* ================== MODULE 2: PROCESS MONITORING / MANAGEMENT =============== */
static bool validProcName(const string &s) {              // name goes through a shell -> whitelist
    if (s.empty() || s.size() > 64 || s[0] == '-') return false;
    for (size_t i = 0; i < s.size(); i++) if (!(isalnum((unsigned char)s[i]) || strchr("._-+", s[i]))) return false;
    return true;
}
static vector<pid_t> findPids(const string &name) {
    vector<pid_t> v; long p;
    istringstream is(runCmd("pgrep " + name + " 2>/dev/null"));
    while (is >> p) v.push_back((pid_t)p);
    return v;
}
static void displayProcesses() {
    say("\nTop 20 processes by CPU usage:");
    cout << runCmd("ps -eo pid,ppid,user,stat,%cpu,%mem,comm --sort=-%cpu 2>/dev/null | head -n 21");
    say("Total running processes: " + trim(runCmd("ps -e --no-headers 2>/dev/null | wc -l")));
    logOp("Module 2: displayed running processes");
}
/* Search by name; withStatus=true is Advanced Feature 3 (PID + status). */
static void searchProcess(bool withStatus) {
    string name = readLine("Enter process name: ");
    if (!validProcName(name)) { err("invalid name (letters, digits, . _ - + only, max 64)."); return; }
    vector<pid_t> v = findPids(name);
    if (v.empty()) { say("Process not found: " + name); logOp("Search '" + name + "': not found"); return; }
    say("Process Found!");
    for (size_t i = 0; i < v.size(); i++) {
        cout << "Process ID: " << v[i] << "  (" << procName(v[i]) << ")";
        if (withStatus) cout << "  Status: " << stateOf(v[i]);
        cout << endl;
    }
    logOp("Search '" + name + "': " + to_string(v.size()) + " match(es)");
}
static void terminateProcess() {
    long pid = readNumber("Enter PID to terminate (0 = cancel): ", 0, 4194304);
    if (pid == 0) { say("Cancelled."); return; }
    if (pid <= 1) { say("Refused: critical system process."); return; }
    if (pid == (long)getpid()) { say("Refused: that is this toolkit itself."); return; }
    if (kill((pid_t)pid, 0) != 0) {                       // signal 0 = existence/permission check only
        if (errno == ESRCH) err("process " + to_string(pid) + " does not exist.");
        else if (errno == EPERM) err("process " + to_string(pid) + " exists but you do not have permission to terminate it.");
        else err(strerror(errno));
        logOp("Terminate " + to_string(pid) + " failed: " + strerror(errno));
        return;
    }
    string nm = procName((pid_t)pid);
    if (pid == (long)getppid()) say("Warning: this is the parent of the toolkit (probably your shell)!");
    if (!confirm("Terminate PID " + to_string(pid) + " (" + nm + ")? (y/n): ")) { say("Cancelled."); return; }
    if (kill((pid_t)pid, SIGTERM) != 0) { err(string("could not terminate process: ") + strerror(errno)); return; }
    usleep(500000);
    char st = procState((pid_t)pid);
    if (kill((pid_t)pid, 0) == 0 && st != 'Z' && st != 0) {
        say("Process ignored SIGTERM and is still running.");
        if (confirm("Force kill with SIGKILL? (y/n): ")) say(kill((pid_t)pid, SIGKILL) == 0 ? "Process killed with SIGKILL." : string("Error: ") + strerror(errno));
    } else cout << "Process " << pid << " (" << nm << ") terminated successfully!" << endl;
    logOp("Terminated PID " + to_string(pid) + " (" + nm + ")");
}

/* ================= MODULE 3: FILE AND DIRECTORY MANAGEMENT ================== */
static void createFileUI() {
    string n = getPath("Enter file name: ");
    if (n.empty()) return;
    int fd = open(n.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0644);      // O_EXCL: fail on duplicates
    if (fd < 0) { err(errno == EEXIST ? "file '" + n + "' already exists." : string("cannot create file: ") + strerror(errno)); logOp("Create file '" + n + "' failed"); return; }
    string t = readLine("Enter initial text (optional, Enter to skip): ");
    if (!t.empty()) put(fd, t + "\n");
    close(fd);
    say("File created successfully!"); logOp("Created file '" + n + "'");
}
static void createDirUI() {
    string n = getPath("Enter directory name: ");
    if (n.empty()) return;
    if (mkdir(n.c_str(), 0755) != 0) { err(errno == EEXIST ? "'" + n + "' already exists." : string("cannot create directory: ") + strerror(errno)); logOp("mkdir '" + n + "' failed"); return; }
    say("Directory created successfully!"); logOp("Created directory '" + n + "'");
}
static void copyUI() {
    string s = getPath("Enter source file name: "); if (s.empty()) return;
    string d = getPath("Enter destination name (or directory): "); if (d.empty()) return;
    string e, used;
    if (copyFile(s, d, e, used)) { say("File copied successfully to '" + used + "'!"); logOp("Copied '" + s + "' -> '" + used + "'"); }
    else { err(e); logOp("Copy '" + s + "' failed: " + e); }
}
static void renameUI() {
    string s = getPath("Enter current name: "); if (s.empty()) return;
    string d = getPath("Enter new name / location: "); if (d.empty()) return;
    struct stat st;
    if (lstat(s.c_str(), &st) != 0) { err("'" + s + "' does not exist."); return; }
    if (lstat(d.c_str(), &st) == 0) { err("'" + d + "' already exists (duplicate name)."); return; }
    if (rename(s.c_str(), d.c_str()) != 0) { err(string("cannot rename: ") + strerror(errno)); return; }
    say("File renamed/moved successfully!"); logOp("Renamed '" + s + "' -> '" + d + "'");
}
static void deleteUI() {
    string n = getPath("Enter file name to delete: "); if (n.empty()) return;
    struct stat st;
    if (lstat(n.c_str(), &st) != 0) { err("'" + n + "' does not exist."); return; }
    if (!confirm("Really delete '" + n + "'? (y/n): ")) { say("Cancelled."); return; }
    if ((S_ISDIR(st.st_mode) ? rmdir(n.c_str()) : unlink(n.c_str())) != 0) { err(errno == ENOTEMPTY ? "directory is not empty." : string("cannot delete: ") + strerror(errno)); return; }
    say("Deleted successfully!"); logOp("Deleted '" + n + "'");
}
static void listUI() {
    string d = readLine("Enter directory (Enter = current): "), e;
    if (d.empty()) d = ".";
    else if (d != "." && !validatePath(d, e)) { err(e); return; }
    DIR *dp = opendir(d.c_str());
    if (!dp) { err(string("cannot open directory: ") + strerror(errno)); return; }
    vector<string> names; struct dirent *de;
    while ((de = readdir(dp))) if (strcmp(de->d_name, ".") && strcmp(de->d_name, "..")) names.push_back(de->d_name);
    closedir(dp);
    sort(names.begin(), names.end());
    cout << "\nContents of '" << d << "' (" << names.size() << " item(s)):" << endl;
    for (size_t i = 0; i < names.size(); i++) {
        struct stat st; char line[512];
        if (lstat((d + "/" + names[i]).c_str(), &st) != 0) continue;
        snprintf(line, sizeof line, "  %s %9lld  %s  %s%s", modeStr(st.st_mode).c_str(), (long long)st.st_size, nowStr("%Y-%m-%d %H:%M", st.st_mtime).c_str(), names[i].c_str(), S_ISDIR(st.st_mode) ? "/" : "");
        say(line);
    }
    logOp("Listed directory '" + d + "'");
}
static void infoUI() {
    string n = getPath("Enter file name: "); if (n.empty()) return;
    struct stat st;
    if (stat(n.c_str(), &st) != 0) { err(string(strerror(errno)) + ": '" + n + "'"); return; }
    struct passwd *pw = getpwuid(st.st_uid); struct group *gr = getgrgid(st.st_gid);
    cout << "\nFile        : " << n << "\nType        : " << (S_ISREG(st.st_mode) ? "regular file" : S_ISDIR(st.st_mode) ? "directory" : "other")
         << "\nSize        : " << (long long)st.st_size << " bytes\nPermissions : " << octStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")"
         << "\nOwner/Group : " << (pw ? pw->pw_name : "?") << " / " << (gr ? gr->gr_name : "?") << "\nInode       : " << (unsigned long long)st.st_ino
         << "\nHard links  : " << (unsigned long)st.st_nlink << "\nLast access : " << nowStr("%Y-%m-%d %H:%M:%S", st.st_atime)
         << "\nLast modify : " << nowStr("%Y-%m-%d %H:%M:%S", st.st_mtime) << endl;
    logOp("File info of '" + n + "'");
}

/* ============== MODULE 4: PROCESS CREATION USING fork() ===================== */
/* fork() returns <0 on failure, 0 in the NEW child, and the child's PID in the parent. */
static void processCreation() {
    say(hdr("PROCESS CREATION"));
    cout << "Creating child processes...\nParent PID: " << getpid() << endl;
    pid_t c1 = spawn([] {                                 // child 1: arithmetic task
        cout << "Child 1 PID: " << getpid() << " (parent PID: " << getppid() << ")" << endl;
        long long sum = 0; for (int i = 1; i <= 1000000; i++) sum += i;
        sleep(1);
        cout << "Child 1: Task = sum of 1..1000000 = " << sum << "\nChild 1: Task completed." << endl;
        return 0;
    });
    if (c1 < 0) return;
    pid_t c2 = spawn([] {                                 // child 2: string task
        cout << "Child 2 PID: " << getpid() << " (parent PID: " << getppid() << ")" << endl;
        string s = "Operating Systems", r(s.rbegin(), s.rend());
        usleep(1500000);
        cout << "Child 2: Task = reversed \"" << s << "\" -> \"" << r << "\"\nChild 2: Task completed." << endl;
        return 0;
    });
    if (c2 < 0) { waitpid(c1, nullptr, 0); return; }
    int count = 0; DIR *d = opendir(".");                 // parent's own, different task
    if (d) { while (readdir(d)) count++; closedir(d); }
    cout << "Parent: Own task = counting entries in working directory -> " << count << endl;
    for (int i = 0, st; i < 2; i++) {
        pid_t w = wait(&st);
        if (w > 0) cout << "Parent: Child " << (w == c1 ? 1 : 2) << " (PID " << w << ") " << describeStatus(st) << endl;
    }
    say("Parent: Both child processes completed.");
    logOp("Module 4: children " + to_string(c1) + " and " + to_string(c2));
}

/* ============== MODULE 5: PROCESS EXECUTION USING exec() ==================== */
/* exec() REPLACES the process image, so we fork() first or the toolkit itself would vanish. */
static void explainExec() {
    say("\nWhy do statements after a successful exec() never run?\n"
        "  exec() does not 'call' a program and come back. It wipes the old program (code, variables,\n"
        "  stack) out of the process and loads the new one in its place. The instructions that followed\n"
        "  the exec() line no longer exist in memory, so there is nothing to return to.\n"
        "  exec() only returns (with -1) when it FAILS, because then nothing was replaced.");
}
static void execDemo(int v) {
    say(hdr("PROCESS EXECUTION"));
    say("Before exec() call\nExecuting another program...");
    pid_t pid = spawn([v] {
        if (v == 1) execlp("echo", "echo", "Hello from the executed program!", (char *)nullptr);        // PATH search, list args
        else if (v == 2) { char *const a[] = {(char *)"ls", (char *)"-l", (char *)".", nullptr}; execv("/bin/ls", a); }  // vector args
        else if (v == 3) execl("/bin/date", "date", (char *)nullptr);                                  // full path, list args
        else execl("/bin/no_such_program", "x", (char *)nullptr);                                      // deliberate failure
        int e = errno;                                    // only reached when exec FAILED
        cout << "This line is AFTER exec(): printed only because exec() FAILED -> " << strerror(e) << endl;
        return 127;
    });
    if (pid < 0) return;
    int st; waitpid(pid, &st, 0);
    if (WIFEXITED(st) && WEXITSTATUS(st) == 127) say("Parent: exec() failed in the child (exit code 127) - error handled gracefully.");
    else say("Execution completed. Child " + describeStatus(st) + ".\nNote: the child's line 'This line is AFTER exec()' never appeared because a\n"
             "successful exec() replaced the child's code (see option 5).");
    logOp("Module 5: exec variant " + to_string(v) + " -> " + describeStatus(st));
}

/* ========== MODULE 6: PROCESS TERMINATION AND SYNCHRONIZATION =============== */
static void demoWait(int code, bool usePid) {            // exit(code) + wait()/waitpid() + exit status
    say(hdr("PROCESS SYNCHRONIZATION"));
    say("Parent: Creating child and then waiting for it...");
    pid_t pid = spawn([code] {
        usleep(300000);
        say("Child: Performing task..."); sleep(1);
        say("Child: Task completed.");
        say("Child: Terminating with exit(" + to_string(code) + ").");
        return code;                                      // spawn() calls exit(code)
    });
    if (pid < 0) return;
    say("Parent: Waiting for child (PID " + to_string(pid) + ") using " + (usePid ? "waitpid()..." : "wait()..."));
    int st = 0;
    if ((usePid ? waitpid(pid, &st, 0) : wait(&st)) < 0) { err(strerror(errno)); return; }
    say("Parent: Child process finished.");
    if (WIFEXITED(st)) say("Child Exit Status: " + to_string(WEXITSTATUS(st)) + (WEXITSTATUS(st) ? "  (failure)" : "  (success)"));
    else say("Child ended abnormally: " + describeStatus(st));
    logOp("Module 6: exit(" + to_string(code) + ") collected via " + (usePid ? "waitpid" : "wait"));
}
static void demoWaitVsWaitpid() {
    say(hdr("wait() vs waitpid()"));
    pid_t a = spawn([] { sleep(2); return 10; });         // slow child, exit code 10
    if (a < 0) return;
    pid_t b = spawn([] { sleep(1); return 20; });         // fast child, exit code 20
    if (b < 0) { waitpid(a, nullptr, 0); return; }
    cout << "Parent: Child A = PID " << a << " (slow, exit 10), Child B = PID " << b << " (fast, exit 20)" << endl;
    int st = 0;
    if (waitpid(a, &st, WNOHANG) == 0) say("Parent: waitpid(A, WNOHANG) returned 0 -> A still running, parent did not block.");
    pid_t r = waitpid(a, &st, 0);                         // waits for A specifically, although B ends first
    say("Parent: waitpid(A) returned PID " + to_string(r) + " -> " + describeStatus(st));
    r = wait(&st);                                        // wait() = any child -> collects B
    say("Parent: wait() returned PID " + to_string(r) + " (Child B) -> " + describeStatus(st));
    say("Summary: wait() takes ANY child; waitpid() targets one PID and supports options like WNOHANG.");
    logOp("Module 6: wait vs waitpid demo");
}
/* Orphan: parent dies first. Double fork keeps the toolkit alive: toolkit -> A -> B.
 * A exits at once so B is orphaned and adopted by init/systemd. B reports through a pipe. */
static void demoOrphan() {
    say(hdr("ORPHAN PROCESS"));
    int fd[2];
    if (pipe(fd) != 0) { err("pipe() failed."); return; }
    pid_t a = spawn([&fd] {
        pid_t apid = getpid();
        spawn([&fd, apid] {                               // process B
            close(fd[0]);
            put(fd[1], "Orphan-to-be (PID " + to_string(getpid()) + "): created by parent PID " + to_string(apid) + "\n");
            sleep(2);                                     // by now A is gone
            put(fd[1], "Orphan (PID " + to_string(getpid()) + "): parent " + to_string(apid) + " has terminated. My parent is NOW PID " +
                       to_string(getppid()) + " (adopted by init/systemd)\n");
            close(fd[1]);
            return 0;
        });
        close(fd[1]);
        return 0;                                         // A terminates immediately
    });
    close(fd[1]);
    if (a < 0) { close(fd[0]); return; }
    say("Toolkit: started process A (PID " + to_string(a) + "); A creates child B and exits.");
    char buf[400]; ssize_t n;
    while ((n = read(fd[0], buf, sizeof buf - 1)) > 0) { buf[n] = 0; cout << buf << flush; }   // 0 = B closed the pipe
    close(fd[0]);
    int st; waitpid(a, &st, 0);                           // reap A so it does not become a zombie
    say("Toolkit: A (PID " + to_string(a) + ") " + describeStatus(st) + ".\nAn orphan is harmless: init/systemd adopts it and wait()s for it later.");
    logOp("Module 6: orphan demo");
}
/* Zombie: child finished, parent has not called wait() yet; its process-table entry remains. */
static void demoZombie() {
    say(hdr("ZOMBIE PROCESS"));
    pid_t c = spawn([] { say("Child (PID " + to_string(getpid()) + "): finishing now with exit(0)."); return 0; });
    if (c < 0) return;
    say("Parent: deliberately NOT calling wait() for 2 seconds...");
    sleep(2);
    say("State of child " + to_string(c) + " (from /proc): " + stateOf(c));
    cout << runCmd("ps -o pid,ppid,stat,comm -p " + to_string(c) + " 2>/dev/null");
    say("(STAT 'Z' / <defunct> = finished but still in the process table)");
    int st; waitpid(c, &st, 0);                           // reaping removes the zombie
    say("Parent: waitpid() called -> child " + describeStatus(st) + ".\nState after waitpid(): " + stateOf(c));
    logOp("Module 6: zombie demo");
}
static void explainTermination() {
    say("\nNORMAL TERMINATION\n  A process calls exit(status). The kernel frees its memory/files and keeps only the exit status,\n"
        "  which the parent collects with wait()/waitpid(). exit(0) = success, non-zero (exit(1)) = failure.\n"
        "\nORPHAN PROCESS\n  The PARENT ends BEFORE the child. The child keeps running, and the kernel re-parents it to\n"
        "  init/systemd (PID 1), which will wait() for it. Low risk - cleaned up automatically.\n"
        "\nZOMBIE PROCESS\n  The CHILD ends BEFORE the parent calls wait(). It is dead (no CPU/memory) but its process-table\n"
        "  entry stays (state Z, <defunct>) until the parent reads the exit status. Many zombies can fill the\n"
        "  process table. Fix: parent calls wait()/waitpid(), or the parent exits (init then reaps them).\n"
        "\nCOMPARISON\n  Normal: child exits, parent waits -> clean.\n  Orphan: parent exits first, child alive -> adopted by init.\n"
        "  Zombie: child exits first, parent never waits -> stale entry remains.");
}

/* ================= MODULE 7: FILE PERMISSIONS MANAGEMENT ==================== */
static void explainPermissions() {
    say("\nr (4) read    : FILE view contents       | DIRECTORY list entries\n"
        "w (2) write   : FILE modify contents     | DIRECTORY create/delete/rename entries\n"
        "x (1) execute : FILE run as a program    | DIRECTORY enter it (cd)\n"
        "Three groups - owner, group, others - each digit = r(4)+w(2)+x(1).\n"
        "  755 = rwxr-xr-x : owner everything, others read+execute (programs, folders)\n"
        "  644 = rw-r--r-- : owner read+write, others read only (normal documents)\n"
        "  700 = rwx------ : owner only (private data)");
}
static bool showPerms(const string &n) {
    struct stat st;
    if (stat(n.c_str(), &st) != 0) { err(string(strerror(errno)) + ": '" + n + "'"); return false; }
    say("Current Permissions: " + octStr(st.st_mode) + " (" + modeStr(st.st_mode) + ")");
    return true;
}
static void chmodUI(const string &n, mode_t m) {
    if (chmod(n.c_str(), m) != 0) { err(string("permission change failed: ") + strerror(errno)); logOp("chmod " + octStr(m) + " '" + n + "' failed"); return; }
    struct stat st; stat(n.c_str(), &st);
    say("Permissions updated successfully!\nNew Permissions: " + octStr(st.st_mode) + " (" + modeStr(st.st_mode) + ")");
    logOp("chmod " + octStr(m) + " '" + n + "'");
}
static void permChange(bool preset) {
    string n = getPath("Enter file name: ");
    if (n.empty() || !showPerms(n)) return;
    mode_t m = 0;
    if (preset) {
        say("1. 755 (rwxr-xr-x)\n2. 644 (rw-r--r--)\n3. 700 (rwx------)");
        int p = readChoice("Choose preset: ", 1, 3);
        if (p < 0) return;
        m = p == 1 ? 0755 : p == 2 ? 0644 : 0700;
    } else {
        string s = readLine("Enter new permissions (e.g. 755, 644, 700): ");
        if (s.size() != 3 || s.find_first_not_of("01234567") != string::npos) { err("enter exactly 3 octal digits (0-7), e.g. 644."); return; }
        m = (mode_t)strtol(s.c_str(), nullptr, 8);
    }
    chmodUI(n, m);
}

/* ============ OPTION 8: ADVANCED FEATURES + INTEGRATION CHALLENGE =========== */
static void healthReport() {                              // Advanced 1
    say(hdr("SYSTEM HEALTH REPORT"));
    Usage m = memUsage(), d = diskUsage(); string load, a, b, c;
    ifstream lf("/proc/loadavg"); load = (lf >> a >> b >> c) ? a + " / " + b + " / " + c : "unavailable";
    ostringstream o;
    o << "Generated  : " << nowStr() << "\nHost / User: " << hostName() << " / " << userName() << "\nCPU        : " << cpuStr()
      << "\nLoad (1/5/15 min): " << load << "\nMemory     : " << usageStr(m) << (m.pct >= 80 ? "  [WARNING]" : "  [OK]")
      << "\nDisk (/)   : " << usageStr(d) << (d.pct >= 80 ? "  [WARNING]" : "  [OK]") << "\nUptime     : " << uptimeStr() << "\n";
    cout << o.str();
    ofstream f("health_report.txt");
    if (f) { f << o.str(); say("Report also saved to health_report.txt"); } else say("Warning: could not save health_report.txt");
    logOp("Health report generated");
}
/* Advanced 2 (also Integration step 8): timestamped copy into backup/ so names never clash. */
static bool backupFile(const string &src, string &out, string &e) {
    struct stat st;
    if (stat(BACKUP_DIR, &st) != 0 && mkdir(BACKUP_DIR, 0755) != 0) { e = string("Cannot create backup directory: ") + strerror(errno); return false; }
    string base = baseName(src), ext; size_t dot = base.find_last_of('.');
    if (dot != string::npos && dot > 0) { ext = base.substr(dot); base = base.substr(0, dot); }
    return copyFile(src, string(BACKUP_DIR) + "/" + base + "_" + nowStr("%Y%m%d_%H%M%S") + ext, e, out);
}
static void autoBackup() {
    say(hdr("AUTOMATIC BACKUP"));
    istringstream is(readLine("Enter file name(s) to back up (separate with spaces): "));
    string f, e, out; int ok = 0, bad = 0;
    while (is >> f) {
        if (!validatePath(f, e)) { say("  [skipped] " + f + ": " + e); bad++; }
        else if (backupFile(f, out, e)) { say("  [ok] " + f + " -> " + out); ok++; }
        else { say("  [failed] " + f + ": " + e); bad++; }
    }
    if (ok + bad == 0) { say("No file names entered."); return; }
    say("Backup finished: " + to_string(ok) + " succeeded, " + to_string(bad) + " failed.");
    logOp("Backup: " + to_string(ok) + " ok, " + to_string(bad) + " failed");
}
static void permAnalyzer() {                              // Advanced 5
    say(hdr("PERMISSION ANALYZER"));
    string n = getPath("Enter file name: "); struct stat st;
    if (n.empty()) return;
    if (stat(n.c_str(), &st) != 0) { err(string(strerror(errno)) + ": '" + n + "'"); return; }
    cout << "File: " << n << "   Mode: " << octStr(st.st_mode) << " (" << modeStr(st.st_mode) << ")\n\n            Read   Write  Execute" << endl;
    const char *who[3] = {"Owner ", "Group ", "Others"};
    for (int i = 0; i < 3; i++) {
        cout << "  " << who[i] << "    ";
        for (int j = 0; j < 3; j++) cout << ((st.st_mode >> (6 - 3 * i + 2 - j)) & 1 ? "YES" : "no ") << (j < 2 ? "    " : "");
        cout << endl;
    }
    logOp("Permission analysis of '" + n + "'");
}
static void resourceWarning() {                           // Advanced 6
    say(hdr("RESOURCE WARNING"));
    long mt = readNumber("Memory usage warning threshold % (1-100): ", 1, 100), dt = readNumber("Disk usage warning threshold % (1-100): ", 1, 100);
    Usage m = memUsage(), d = diskUsage(); bool warn = false;
    if (m.ok) { cout << "Memory usage: " << m.pct << "% (threshold " << mt << "%)" << endl; if (m.pct >= mt) { say("  *** WARNING: memory usage crossed the threshold! ***"); warn = true; } }
    if (d.ok) { cout << "Disk usage  : " << d.pct << "% (threshold " << dt << "%)" << endl; if (d.pct >= dt) { say("  *** WARNING: disk usage crossed the threshold! ***"); warn = true; } }
    if (!warn) say("All resources are below the selected thresholds.");
    logOp(string("Resource check: ") + (warn ? "WARNING" : "OK"));
}
static void multipleChildren() {                          // Advanced 7
    say(hdr("MULTIPLE CHILD MANAGEMENT"));
    long n = readNumber("How many children (3-6)? ", 3, 6);
    vector<pid_t> pids; cout << "Parent PID: " << getpid() << endl;
    for (long i = 0; i < n; i++) {
        pid_t p = spawn([i, n] {                          // exit codes 0, 3, 6, 9 ...; later children finish first
            usleep((useconds_t)((n - i) * 300000));
            cout << "Child " << i + 1 << " (PID " << getpid() << ") finishing with exit code " << i * 3 << endl;
            return (int)(i * 3);
        });
        if (p < 0) break;
        pids.push_back(p);
    }
    say("Parent: collecting results in creation order with waitpid()...");
    for (size_t i = 0; i < pids.size(); i++) {
        int st = 0;
        if (waitpid(pids[i], &st, 0) < 0) { err(strerror(errno)); continue; }
        say("  Result: Child " + to_string(i + 1) + " (PID " + to_string(pids[i]) + ") " + describeStatus(st) +
            (WIFEXITED(st) && WEXITSTATUS(st) == (int)i * 3 ? "  [expected]" : "  [UNEXPECTED]"));
    }
    logOp("Managed " + to_string(pids.size()) + " children with waitpid");
}
static void viewLog() {                                   // Advanced 4 viewer
    say(hdr("EXECUTION LOG (last 40 entries)"));
    ifstream f(LOG_FILE); vector<string> v; string l;
    while (getline(f, l)) v.push_back(l);
    for (size_t i = v.size() > 40 ? v.size() - 40 : 0; i < v.size(); i++) say(v[i]);
    say("(" + to_string(v.size()) + " total entries in " + LOG_FILE + ")");
}

/* INTEGRATION CHALLENGE: Student File Processing System (8 steps in one sequence). */
static void integrationChallenge() {
    say(hdr("INTEGRATION CHALLENGE: STUDENT FILE PROCESSING SYSTEM"));
    logOp("Integration challenge started");
    const string dir = "StudentRecords", file = "StudentRecords/student.txt";
    struct stat st;
    say("\n[Step 1/8] Creating directory '" + dir + "'...");
    if (mkdir(dir.c_str(), 0755) == 0) say("  Directory created.");
    else if (errno == EEXIST && stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode)) say("  Directory already exists - reusing it.");
    else { err(string(strerror(errno)) + ". Challenge aborted."); return; }

    say("[Step 2/8] Creating file '" + file + "'...");
    int fd = open(file.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { err(string(strerror(errno)) + ". Challenge aborted."); return; }
    put(fd, "Student Record\nRoll No : 000\nName    : Sample Student\nCourse  : Operating Systems\nCreated : " + nowStr() + "\n");
    close(fd); say("  File created.");

    say("[Step 3/8] Setting permission to 644...");
    if (chmod(file.c_str(), 0644) != 0) { err(string(strerror(errno)) + ". Challenge aborted."); return; }
    stat(file.c_str(), &st); say("  Permissions now: " + octStr(st.st_mode) + " (" + modeStr(st.st_mode) + ")");

    say("[Step 4/8] Creating child process with fork()...\n[Step 5/8] Child will exec() 'ls -l " + dir + "' (a separate program)...");
    say("  Parent PID: " + to_string(getpid()));
    pid_t pid = spawn([&dir] {
        say("  Child PID " + to_string(getpid()) + ": executing ls -l ...");
        execlp("ls", "ls", "-l", dir.c_str(), (char *)nullptr);
        say(string("  Child: exec() failed: ") + strerror(errno));      // only reached on failure
        return 127;
    });
    if (pid < 0) { say("  Challenge aborted."); return; }

    say("[Step 6/8] Parent waiting for child (PID " + to_string(pid) + ") with waitpid()...");
    int status = 0;
    if (waitpid(pid, &status, 0) < 0) { err(strerror(errno)); return; }
    say("[Step 7/8] Final process status: child PID " + to_string(pid) + " " + describeStatus(status) + ".");

    say("[Step 8/8] Creating backup of student file...");
    string e, bk;
    if (!backupFile(file, bk, e)) { say("  Backup failed: " + e); return; }
    say("  Backup created: " + bk + "\n\nIntegration Challenge completed successfully!");
    logOp("Integration challenge completed (child " + describeStatus(status) + ", backup " + bk + ")");
}

/* ================================ MAIN MENU ================================= */
int main() {
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) { perror("getcwd"); return 1; }
    g_work = cwd;                                         // all file operations are confined here
    g_log = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0644);
    logOp("Toolkit started (working dir " + g_work + ")");

    Menu monitor = {{"Display Running Processes", displayProcesses}, {"Search for a Process", [] { searchProcess(false); }}, {"Terminate a Process", terminateProcess}};
    Menu files = {{"Create File", createFileUI}, {"Create Directory", createDirUI}, {"Copy File", copyUI}, {"Rename File", renameUI},
                  {"Delete File", deleteUI}, {"List Files", listUI}, {"File Information", infoUI}};
    Menu execs = {{"execlp() - run 'echo'", [] { execDemo(1); }}, {"execv() - run 'ls -l'", [] { execDemo(2); }}, {"execl() - run 'date'", [] { execDemo(3); }},
                  {"exec() failure demo (invalid program)", [] { execDemo(4); }}, {"Explain: why code after exec() does not run", explainExec}};
    Menu sync = {{"Normal termination: exit(0) + wait()", [] { demoWait(0, false); }}, {"Failure termination: exit(1) + waitpid()", [] { demoWait(1, true); }},
                 {"wait() vs waitpid() (two children, WNOHANG)", demoWaitVsWaitpid}, {"Orphan process demo", demoOrphan}, {"Zombie process demo", demoZombie},
                 {"Explain normal vs orphan vs zombie", explainTermination}};
    Menu perms = {{"View Permissions", [] { string n = getPath("Enter file name: "); if (!n.empty()) { showPerms(n); logOp("Viewed permissions of '" + n + "'"); } }},
                  {"Change Permissions (octal value)", [] { permChange(false); }}, {"Apply preset (755 / 644 / 700)", [] { permChange(true); }},
                  {"Explain read, write, execute", explainPermissions}};
    Menu adv = {{"Integration Challenge (Student File Processing System)", integrationChallenge}, {"System Health Report", healthReport},
                {"Automatic Backup", autoBackup}, {"Process Status Search", [] { say(hdr("PROCESS STATUS SEARCH")); searchProcess(true); }},
                {"Permission Analyzer", permAnalyzer}, {"Resource Warning", resourceWarning}, {"Multiple Child Management", multipleChildren},
                {"View Execution Log", viewLog}};
    Menu mainMenu = {{"System Information", systemInformation},
                     {"Process Monitoring", [&] { logOp("Opened: Process Monitoring"); runMenu(hdr("PROCESS MONITORING"), monitor, "Back to Main Menu"); }},
                     {"File and Directory Management", [&] { logOp("Opened: File Management"); runMenu(hdr("FILE MANAGEMENT"), files, "Back to Main Menu"); }},
                     {"Process Creation (fork)", processCreation},
                     {"Process Execution (exec)", [&] { logOp("Opened: Process Execution"); runMenu(hdr("PROCESS EXECUTION"), execs, "Back to Main Menu"); }},
                     {"Process Termination and Synchronization", [&] { logOp("Opened: Synchronization"); runMenu(hdr("PROCESS TERMINATION AND SYNCHRONIZATION"), sync, "Back to Main Menu"); }},
                     {"File Permissions Management", [&] { logOp("Opened: Permissions"); runMenu(hdr("FILE PERMISSIONS"), perms, "Back to Main Menu"); }},
                     {"Advanced Features", [&] { logOp("Opened: Advanced Features"); runMenu(hdr("ADVANCED FEATURES"), adv, "Back to Main Menu"); }}};
    runMenu("\n========================================\n LINUX SYSTEM ADMINISTRATION TOOLKIT\n========================================", mainMenu, "Exit", "Enter your choice: ");
    say("Goodbye!");
    logOp("Toolkit exited normally");
    return 0;
}
