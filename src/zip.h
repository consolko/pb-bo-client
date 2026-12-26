#pragma once
#include "file_executor.h"
#include <QFile>
#include <QMap>
#include <QtEndian>
#include <zlib.h>
#include <algorithm>
#include <QSaveFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <optional>

inline quint16 u16(const QByteArray &b, int p) { return qFromLittleEndian<quint16>(b.constData()+p); }
inline quint32 u32(const QByteArray &b, int p) { return qFromLittleEndian<quint32>(b.constData()+p); }
// Bounded ZIP reading for EPUB; streaming extraction to a fixed destination for OTA.
struct Zip {
    QMap<QString, QByteArray> entries;
    qint64 budget = 32 * 1024 * 1024;
    explicit Zip(const QString &path) : storage(path), file(storage) {
        if (storage.open(QIODevice::ReadOnly)) readDirectory();
    }
#ifdef BOOKORBIT_TEST_HTTP
    explicit Zip(QIODevice &device) : file(device) {
        if (file.isReadable()) readDirectory();
    }
#endif
private:
    QFile storage;
    QIODevice &file;
    qint64 centralOffset = 0;
    void readDirectory() {
        const auto length = file.size();
        if (length < 22 || length > 100 * 1024 * 1024) return;
        const auto start = qMax(qint64(0), length-65557);
        if (!file.seek(start)) return;
        const auto tail = file.read(length-start);
        if (tail.size()!=length-start) return;
        int end = tail.size()-22;
        for (; end >= 0; --end)
            if (u32(tail,end) == 0x06054b50 && end+22+u16(tail,end+20) == tail.size()) break;
        if (end < 0 || u16(tail,end+4) || u16(tail,end+6) || u16(tail,end+8) != u16(tail,end+10)) return;
        const auto size = u32(tail,end+12), offset = u32(tail,end+16);
        if (size > 4*1024*1024 || qint64(offset)+size > start+end || !file.seek(offset)) return;
        centralOffset=offset;
        const auto dir = file.read(size);
        if (dir.size()!=qint64(size)) return;
        int p = 0;
        for (int i=0; i<u16(tail,end+10); ++i) {
            if (p+46 > dir.size() || u32(dir,p) != 0x02014b50) { entries.clear(); return; }
            const int n = u16(dir,p+28), extra = u16(dir,p+30), comment = u16(dir,p+32);
            if (p+46+n+extra+comment > dir.size() || u16(dir,p+34)) { entries.clear(); return; }
            const QString name = QString::fromUtf8(dir.mid(p+46,n));
            if (entries.contains(name)) { entries.clear(); return; }
            entries[name] = dir.mid(p,46);
            p += 46+n+extra+comment;
        }
        if (p!=dir.size()) entries.clear();
    }
    struct Member {
        qint64 offset;
        quint32 compressed, size, crc;
        int method;
    };
    std::optional<Member> member(const QString &name) {
        const auto h = entries.value(name);
        if (h.size()!=46 || (u16(h,8)&1) || (u16(h,10)!=0 && u16(h,10)!=8)) return {};
        const auto offset=u32(h,42), compressed=u32(h,20);
        if (qint64(offset)+30 > centralOffset || !file.seek(offset)) return {};
        const auto local=file.read(30);
        if (local.size()!=30 || u32(local,0)!=0x04034b50 || u16(local,8)!=u16(h,10) || (u16(local,6)&1)) return {};
        const auto length=u16(local,26);
        const auto data=qint64(offset)+30+length+u16(local,28);
        if (data+compressed>centralOffset) return {};
        const auto filename=file.read(length);
        if (filename.size()!=length || QString::fromUtf8(filename)!=name) return {};
        return Member{data,compressed,u32(h,24),u32(h,16),u16(h,10)};
    }
public:
    bool contains(const QString &name) { return member(name).has_value(); }
    QByteArray read(const QString &name, qint64 limit = 8 * 1024 * 1024) {
        const auto entry = member(name);
        if (!entry) return {};
        const auto [offset,compressed,size,expectedCrc,method] = *entry;
        if (size>limit || compressed>8*1024*1024 || size>budget || !file.seek(offset)) return {};
        QByteArray out;
        if (method==0) out=file.read(compressed);
        else {
            out.resize(size);
            z_stream z{};
            z.next_out=reinterpret_cast<Bytef *>(out.data()); z.avail_out=out.size();
            if (inflateInit2(&z,-MAX_WBITS)!=Z_OK) return {};
            const auto cleanup = qScopeGuard([&] { inflateEnd(&z); });
            quint32 remaining=compressed; int rc=Z_OK;
            while (remaining && rc==Z_OK && !fileTaskCancelled()) {
                const auto input=file.read(qMin(remaining,quint32(65536)));
                if (input.isEmpty()) break;
                remaining-=input.size();
                z.next_in=reinterpret_cast<Bytef *>(const_cast<char *>(input.constData())); z.avail_in=input.size();
                rc=inflate(&z,remaining ? Z_NO_FLUSH : Z_FINISH);
                if (z.avail_in) break;
            }
            if (fileTaskCancelled() || rc!=Z_STREAM_END || z.total_out!=size || z.total_in!=compressed) return {};
        }
        if (quint32(out.size())!=size || crc32(0,reinterpret_cast<const Bytef *>(out.constData()),out.size())!=expectedCrc) return {};
        budget-=size;
        return out;
    }
    bool extract(const QString &name, const QString &destination, qint64 expected, QString *error) {
        auto fail=[&](const QString &text) { if(error) *error=text; return false; };
        for(auto it=entries.begin();it!=entries.end();++it) {
            const auto parts=it.key().split('/');
            if(it.key().startsWith('/') || it.key().contains('\\') || parts.contains("..") ||
               parts.contains(".") || (u32(it.value(),38)>>16 & 0170000)==0120000)
                return fail("Unsafe ZIP entry");
        }
        const auto entry = member(name);
        if(!entry || expected<1 || expected>32*1024*1024 || QFileInfo(destination).isSymLink()) return fail("Invalid ZIP member");
        const auto [offset,compressed,size,expectedCrc,method] = *entry;
        if(size!=expected || compressed>32*1024*1024) return fail("Invalid ZIP size");
        if(!file.seek(offset)) return fail("Cannot seek ZIP member");
        QSaveFile out(destination); out.setDirectWriteFallback(false);
        if(!out.open(QIODevice::WriteOnly)) return fail(out.errorString());
        const bool deflated = method==8;
        z_stream z{}; if(deflated && inflateInit2(&z,-MAX_WBITS)!=Z_OK) return fail("Cannot initialize ZIP decoder");
        const auto cleanup = qScopeGuard([&] { if (deflated) inflateEnd(&z); });
        qint64 remaining=compressed,written=0; uLong crc=crc32(0,nullptr,0); int rc=Z_OK; bool ok=true;
        char buffer[65536];
        while(remaining>0 && ok) {
            if(fileTaskCancelled()) { ok=false; break; }
            const auto input=file.read(qMin(remaining,qint64(65536)));
            if(input.isEmpty()) { ok=false; break; }
            remaining-=input.size();
            z.next_in=reinterpret_cast<Bytef*>(const_cast<char*>(input.constData())); z.avail_in=input.size();
            do {
                qint64 count=input.size(); const char *data=input.constData();
                if(method==8) {
                    const auto available=z.avail_in;
                    z.next_out=reinterpret_cast<Bytef*>(buffer); z.avail_out=sizeof(buffer);
                    rc=inflate(&z,Z_NO_FLUSH); count=sizeof(buffer)-z.avail_out; data=buffer;
                    if(rc==Z_BUF_ERROR && !z.avail_in && !count && remaining>0) break;
                    if(rc!=Z_OK && rc!=Z_STREAM_END) { ok=false; break; }
                    if(rc!=Z_STREAM_END && !count && z.avail_in==available) { ok=false; break; }
                }
                if(written+count>expected || out.write(data,count)!=count) { ok=false; break; }
                written+=count; crc=crc32(crc,reinterpret_cast<const Bytef*>(data),count);
                if(method==0) { z.avail_in=0; break; }
                if(rc==Z_STREAM_END) { if(z.avail_in || remaining) ok=false; break; }
            } while(z.avail_in || z.avail_out==0);
        }
        if(method==8) ok=ok && rc==Z_STREAM_END && z.total_in==compressed;
        if(!ok || written!=expected || crc!=expectedCrc) { out.cancelWriting(); return fail("Damaged ZIP member"); }
        if(fileTaskCancelled()) { out.cancelWriting(); return fail("Cancelled"); }
        return out.commit() || fail(out.errorString());
    }
};
