// sudo apt update
// sudo apt install -y build-essential qtbase5-dev qt5-qmake

/*
Build:
    cd /mnt/d/Wipro
    qmake -project "QT += widgets"
    nano Wipro.pro:
        QT += widgets
        CONFIG += c++17 console
        SOURCES = main.cpp
        TARGET = sysmon-qt
    qmake
    make clean
    make
    export DISPLAY=:0
    ./sysmon-qt
*/
#include <QApplication>
#include <QHeaderView>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <QLabel>

#include <unistd.h>
#include <dirent.h>

#include <fstream>
#include <iostream>
#include <string>
#include <sstream>
#include <string>
#include <vector>
#include <unordered_map>
#include <cmath>
#include <algorithm>

using namespace std;

using ull = unsigned long long;

struct ProcSample {
    pid_t pid;
    ull total_time_jiffies;
    long rss_pages;
    unsigned long long read_bytes;
    unsigned long long write_bytes;
    string name;
};

struct ProcUsage {
    pid_t pid;
    string name;
    double cpu_percent;
    double mem_mb;
    double disk_kbs;
};

static bool readFile(const string &path, string &out) {
    ifstream f(path);
    if (!f.is_open()) return false;
    ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

bool readTotalJiffies(ull &total) {
    string s;
    if (!readFile("/proc/stat", s)) return false;
    istringstream iss(s);
    string cpu;
    iss >> cpu;
    if (cpu.substr(0,3) != "cpu") return false;
    ull x, sum = 0;
    while (iss >> x) sum += x;
    total = sum;
    return true;
}

bool readProcStat(pid_t pid, ProcSample &ps) {
    string path = "/proc/" + to_string(pid) + "/stat";
    string s;
    if (!readFile(path, s)) return false;

    size_t rparen = s.rfind(')');
    if (rparen == string::npos) return false;
    size_t lparen = s.find('(');
    string comm = "";
    if (lparen != string::npos && lparen < rparen) {
        comm = s.substr(lparen+1, rparen - lparen - 1);
    }
    string rest = s.substr(rparen + 2);
    istringstream iss(rest);
    vector<string> fields;
    string token;
    while (iss >> token) fields.push_back(token);
    if (fields.size() < 24) return false;
    ull utime = stoull(fields[13]);
    ull stime = stoull(fields[14]);
    long rss = stol(fields[23]);

    unsigned long long rbytes = 0, wbytes = 0;
    string ioPath = "/proc/" + to_string(pid) + "/io";
    string ioStr;
    if (readFile(ioPath, ioStr)) {
        istringstream ioss(ioStr);
        string line;
        while (getline(ioss, line)) {
            if (line.rfind("read_bytes:", 0) == 0) {
                istringstream tmp(line.substr(strlen("read_bytes:")));
                tmp >> rbytes;
            } else if (line.rfind("write_bytes:", 0) == 0) {
                istringstream tmp(line.substr(strlen("write_bytes:")));
                tmp >> wbytes;
            }
        }
    }

    ps.pid = pid;
    ps.name = comm;
    ps.total_time_jiffies = utime + stime;
    ps.rss_pages = rss;
    ps.read_bytes = rbytes;
    ps.write_bytes = wbytes;
    return true;
}

vector<ProcSample> collectSnapshot() {
    vector<ProcSample> res;
    DIR *d = opendir("/proc");
    if (!d) return res;
    struct dirent *entry;
    while ((entry = readdir(d)) != nullptr) {
        if (entry->d_type != DT_DIR) continue;
        string name = entry->d_name;
        if (!all_of(name.begin(), name.end(), ::isdigit)) continue;
        pid_t pid = stoi(name);
        ProcSample ps;
        if (readProcStat(pid, ps)) res.push_back(ps);
    }
    closedir(d);
    return res;
}

unordered_map<pid_t, ProcSample> toMap(const vector<ProcSample>& v) {
    unordered_map<pid_t, ProcSample> m;
    m.reserve(v.size()*2);
    for (auto &p : v) m[p.pid] = p;
    return m;
}

vector<ProcUsage> computeUsage(const vector<ProcSample>& s1, const vector<ProcSample>& s2,
                                    ull total1, ull total2, int page_size_kb, double interval_sec, int topN = 200) {
    auto m1 = toMap(s1);
    vector<ProcUsage> usages;
    ull totalDelta = (total2 > total1) ? (total2 - total1) : 1;
    for (const auto &p2 : s2) {
        auto it = m1.find(p2.pid);
        if (it == m1.end()) continue;
        ull procDelta = (p2.total_time_jiffies > it->second.total_time_jiffies) ?
                        (p2.total_time_jiffies - it->second.total_time_jiffies) : 0;
        double cpuPct = 100.0 * ((double)procDelta / (double)totalDelta);
        double mem_mb = (double)(p2.rss_pages * page_size_kb) / 1024.0;
        unsigned long long rdelta = (p2.read_bytes >= it->second.read_bytes) ? (p2.read_bytes - it->second.read_bytes) : 0;
        unsigned long long wdelta = (p2.write_bytes >= it->second.write_bytes) ? (p2.write_bytes - it->second.write_bytes) : 0;
        double disk_kbs = ((double)(rdelta + wdelta) / interval_sec) / 1024.0;
        usages.push_back({p2.pid, p2.name, cpuPct, mem_mb, disk_kbs});
    }

    sort(usages.begin(), usages.end(), [](const ProcUsage &a, const ProcUsage &b){
        if (fabs(a.cpu_percent - b.cpu_percent) > 1e-9) return a.cpu_percent > b.cpu_percent;
        if (fabs(a.mem_mb - b.mem_mb) > 1e-6) return a.mem_mb > b.mem_mb;
        return a.disk_kbs > b.disk_kbs;
    });

    if ((int)usages.size() > topN) usages.resize(topN);
    return usages;
}

class SysMonWidget : public QWidget {
    Q_OBJECT
public:
    SysMonWidget(QWidget *parent = nullptr) : QWidget(parent) {
        QVBoxLayout *lay = new QVBoxLayout(this);
        headerLabel = new QLabel("System Monitor (click headers to sort)", this);
        table = new QTableWidget(this);
        table->setColumnCount(5);
        QStringList cols = {"PID", "Name", "CPU (%)", "Mem (kB)", "Disk (KB/s)"};
        table->setHorizontalHeaderLabels(cols);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        table->setSortingEnabled(true);
        table->verticalHeader()->setVisible(false);
        lay->addWidget(headerLabel);
        lay->addWidget(table);

        timer = new QTimer(this);
        connect(timer, &QTimer::timeout, this, &SysMonWidget::onRefresh);
        intervalMs = 2000;
        timer->start(intervalMs);

        readTotalJiffies(totalPrev);
        snapPrev = collectSnapshot();
        page_size_kb = sysconf(_SC_PAGESIZE) / 1024;
    }

public slots:
    void onRefresh() {
        ull totalNow = 0;
        readTotalJiffies(totalNow);
        auto snapNow = collectSnapshot();
        double interval_sec = intervalMs / 1000.0;
        auto usages = computeUsage(snapPrev, snapNow, totalPrev, totalNow, page_size_kb, interval_sec, 1000);

        table->setRowCount((int)usages.size());
        for (int r = 0; r < (int)usages.size(); ++r) {
            const auto &u = usages[r];
            QTableWidgetItem *itPid = new QTableWidgetItem(QString::number(u.pid));
            QTableWidgetItem *itName = new QTableWidgetItem(QString::fromStdString(u.name));
            QTableWidgetItem *itCpu = new QTableWidgetItem(QString::number(u.cpu_percent, 'f', 2));
            QTableWidgetItem *itMem = new QTableWidgetItem(QString::number(u.mem_mb, 'f', 2));
            QTableWidgetItem *itDisk = new QTableWidgetItem(QString::number(u.disk_kbs, 'f', 2));

            itPid->setData(Qt::UserRole, QVariant((int)u.pid));
            itCpu->setData(Qt::UserRole, QVariant(u.cpu_percent));
            itMem->setData(Qt::UserRole, QVariant(u.mem_mb));
            itDisk->setData(Qt::UserRole, QVariant(u.disk_kbs));

            table->setItem(r, 0, itPid);
            table->setItem(r, 1, itName);
            table->setItem(r, 2, itCpu);
            table->setItem(r, 3, itMem);
            table->setItem(r, 4, itDisk);
        }
        for (int c=0;c<table->columnCount();++c) {
            table->horizontalHeader()->setSectionsClickable(true);
        }
        snapPrev.swap(snapNow);
        totalPrev = totalNow;
    }

private:
    QLabel *headerLabel;
    QTableWidget *table;
    QTimer *timer;
    int intervalMs;
    int page_size_kb;

    ull totalPrev = 0;
    vector<ProcSample> snapPrev;
};

#include "main.moc"

int main(int argc, char **argv) {
    QApplication app(argc, argv);
    SysMonWidget w;
    w.resize(900, 600);
    w.show();
    return app.exec();
}