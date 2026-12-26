#pragma once
#include "zip.h"
#include <QBuffer>

static void zipIoChecks(const QString &root) {
    struct Input final : QBuffer {
        qint64 failedSeek = -1;
        int headerSeeks = 0;
        bool seek(qint64 offset) override {
            if (offset == 0) ++headerSeeks;
            return offset != failedSeek && QBuffer::seek(offset);
        }
    };
    const auto archive = bytes(root + "/plain.epub");
    const auto path = root + "/zip-member";
    const QByteArray payload = "application/epub+zip";
    // The test EPUB starts with a stored "mimetype" entry without extras.
    constexpr int start = 30 + 8;
    const auto central = archive.indexOf("PK\x01\x02");
    require(central > start && central + 46 <= archive.size() && archive.mid(start, payload.size()) == payload,
            "identify the first ZIP member in the fixture");
    for (const QByteArray fault : {"none", "header seek", "short header", "short name",
                                   "data seek", "short payload", "invalid deflate"}) {
        Input input;
        input.setData(archive);
        if (fault == "invalid deflate") {
            auto &data = input.buffer();
            data[8] = data[central + 10] = 8;
            data[start] = 7; // Reserved DEFLATE block type.
        }
        require(input.open(QIODevice::ReadOnly), "open ZIP device");
        Zip zip(input);
        require(zip.contains("mimetype"), "parse the directory and validate the local header before the I/O fault");
        input.headerSeeks = 0;
        if (fault == "header seek") input.failedSeek = 0;
        if (fault == "short header") input.buffer().truncate(29);
        if (fault == "short name") input.buffer().truncate(start - 1);
        if (fault == "data seek") input.failedSeek = start;
        if (fault == "short payload") input.buffer().truncate(start + 2);
        mode(path, "previous");
        QString error;
        const bool ok = zip.extract("mimetype", path, payload.size(), &error);
        require(input.headerSeeks == 1, "extraction uses exactly one checked local header");
        if (fault == "none") {
            require(ok && error.isEmpty() && bytes(path) == payload && zip.read("mimetype") == payload,
                    "valid member can be read and extracted");
        } else {
            require(!ok && !error.isEmpty() && bytes(path) == "previous" && zip.read("mimetype").isEmpty(),
                    ("ZIP failure leaves existing destination intact: " + fault).constData());
        }
    }
}
