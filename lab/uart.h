#pragma once

#include <QJsonObject>
#include <memory>

namespace lab {
class Store;

// Клиент локального UART QEMU. Все вызовы в потоке событий QCoreApplication.
class Uart final {
public:
    explicit Uart(quint16 port);
    ~Uart();

    QJsonObject status();
    QJsonObject command(const QJsonObject& body);
    QJsonObject save(Store& store, const QJsonObject& body);
private:
    struct Impl;
    std::unique_ptr<Impl> d;
};
} // namespace lab
