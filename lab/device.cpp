#include "api.h"
#include "tripole/codec.h"

#include <QDeadlineTimer>
#include <QNetworkProxy>
#include <QTcpSocket>
#include <QtEndian>
#include <atomic>

namespace lab {
namespace {
struct Block {
    const char* scenario;
    quint16 address;
    quint16 words;
    quint32 session;
    trp_operation operation;
};

constexpr Block blocks[] = {
    {"O01",  0, 21,  9, TRP_OPEN},
    {"O02", 32, 27, 10, TRP_OPEN},
    {"G01", 64, 21,  1, TRP_CLOSE},
    {"G02", 96, 27,  2, TRP_CLOSE}
};

struct LinkFailure {};

QByteArray requestBlock(quint16 port, const Block& block) {
    static std::atomic<quint16> sequence{1};
    const quint16 transaction = sequence.fetch_add(1, std::memory_order_relaxed);
    QByteArray request(12, 0);
    qToBigEndian(transaction, request.data());
    qToBigEndian<quint16>(6, request.data() + 4);
    request[6] = 1; // unit
    request[7] = 3; // read holding registers
    qToBigEndian(block.address, request.data() + 8);
    qToBigEndian(block.words, request.data() + 10);

    QTcpSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    socket.setReadBufferSize(260);
    // Один срок на соединение, отправку и все фрагменты ответа.
    const QDeadlineTimer deadline(600, Qt::PreciseTimer);
    auto remaining = [&] {
        const auto ms = deadline.remainingTime();
        if (ms <= 0) throw LinkFailure{};
        return static_cast<int>(ms);
    };
    socket.connectToHost(QHostAddress::LocalHost, port);
    if (!socket.waitForConnected(remaining()) || socket.write(request) != request.size())
        throw LinkFailure{};
    while (socket.bytesToWrite() > 0) {
        if (!socket.waitForBytesWritten(remaining())) throw LinkFailure{};
    }
    auto receive = [&](int n) {
        QByteArray bytes;
        while (bytes.size() < n) {
            if (!socket.bytesAvailable() && !socket.waitForReadyRead(remaining()))
                throw LinkFailure{};
            const auto chunk = socket.read(n - bytes.size());
            if (chunk.isEmpty()) throw LinkFailure{};
            bytes += chunk;
        }
        return bytes;
    };

    const auto header = receive(7);
    const int size = block.words * 2;
    if (qFromBigEndian<quint16>(header.constData()) != transaction ||
        qFromBigEndian<quint16>(header.constData() + 2) != 0 ||
        qFromBigEndian<quint16>(header.constData() + 4) != size + 3 ||
        header.at(6) != 1)
        throw Error{503, QStringLiteral("Неверный заголовок ответа Modbus TCP")};

    const auto pdu = receive(2 + size);
    if (pdu.at(0) != 3 || pdu.at(1) != size)
        throw Error{503, QStringLiteral("Неверная функция или длина блока Modbus TCP")};
    const auto frame = pdu.mid(2);
    trp_header parsed{};
    if (trp_check_frame(reinterpret_cast<const uint8_t*>(frame.constData()),
                        frame.size(), &parsed) != TRP_OK ||
        parsed.operation != block.operation || parsed.session_id != block.session)
        throw Error{503, QStringLiteral("Повреждённый кадр или другой сценарий измерения")};
    return frame;
}
} // namespace

QByteArray readFrame(quint16 devicePort, const QString& scenario) {
    for (const auto& block : blocks) {
        if (scenario != QLatin1String(block.scenario)) continue;
        if (!devicePort) throw Error{503, QStringLiteral("Имитатор отключён")};
        for (int attempt = 0; attempt < 2; ++attempt) {
            try {
                return requestBlock(devicePort, block);
            } catch (const LinkFailure&) {
                // Повторяем только потерю связи. Дефектный ответ не подменяем.
            }
        }
        throw Error{503, QStringLiteral("Нет связи с имитатором после двух попыток")};
    }
    throw Error{400, QStringLiteral("Неизвестный сценарий измерения")};
}
} // namespace lab
