#ifndef DEVOPCUA_EVENTPUBLISHER_H
#define DEVOPCUA_EVENTPUBLISHER_H

#include <memory>
#include <string>
#include <vector>

#include "devOpcua.h"

namespace DevOpcua {

class EventPublisher
{
public:
    EventPublisher(const std::string &name, const std::vector<EventFieldInfo> &fields);
    ~EventPublisher();

    void post(const std::vector<EventFieldValue> &values);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace DevOpcua

#endif // DEVOPCUA_EVENTPUBLISHER_H
