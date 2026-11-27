#include "EventPublisher.h"

#include <stdexcept>

#include <epicsTime.h>

#include <pvxs/data.h>
#include <pvxs/iochooks.h>
#include <pvxs/sharedpv.h>
#include <pvxs/server.h>

namespace DevOpcua {

namespace {

pvxs::Member
eventPayloadMember(const EventFieldInfo &field)
{
    switch (field.type) {
    case EventFieldType::boolean:
        return pvxs::members::Bool(field.name);
    case EventFieldType::int32:
        return pvxs::members::Int32(field.name);
    case EventFieldType::int64:
        return pvxs::members::Int64(field.name);
    case EventFieldType::doublePrecision:
        return pvxs::members::Float64(field.name);
    case EventFieldType::string:
        return pvxs::members::String(field.name);
    }
    throw std::logic_error("invalid OPC UA event payload field type");
}

void
setTimeStamp(pvxs::Value &value)
{
    epicsTimeStamp now;
    epicsTimeGetCurrent(&now);
    value["timeStamp.secondsPastEpoch"].from(
        static_cast<std::int64_t>(now.secPastEpoch) + POSIX_TIME_AT_EPICS_EPOCH);
    value["timeStamp.nanoseconds"].from(static_cast<std::int32_t>(now.nsec));
    value["timeStamp.userTag"].from(static_cast<std::int32_t>(0));
}

} // namespace

struct EventPublisher::Impl {
    std::vector<EventFieldInfo> fields;
    pvxs::TypeDef payloadType;
    pvxs::TypeDef ntUnionType;
    pvxs::server::SharedPV sharedPV;

    Impl(const std::string &name, const std::vector<EventFieldInfo> &fields)
        : fields(fields)
        , payloadType(makePayloadType(fields))
        , ntUnionType(pvxs::TypeCode::Struct,
                      "epics:nt/NTUnion:1.0",
                      {pvxs::members::Any("value"),
                       pvxs::members::String("descriptor"),
                       pvxs::members::Struct("timeStamp", "time_t",
                                             {pvxs::members::Int64("secondsPastEpoch"),
                                              pvxs::members::Int32("nanoseconds"),
                                              pvxs::members::Int32("userTag")})})
        , sharedPV(pvxs::server::SharedPV::buildReadonly())
    {
        auto initial = ntUnionType.create();
        initial["descriptor"].from(std::string("OPC UA event"));
        setTimeStamp(initial);
        sharedPV.open(initial);
        pvxs::ioc::server().addPV(name + ":PVA", sharedPV);
    }

    static pvxs::TypeDef makePayloadType(const std::vector<EventFieldInfo> &fields)
    {
        std::vector<pvxs::Member> members;
        members.reserve(fields.size());
        for (const EventFieldInfo &field : fields)
            members.push_back(eventPayloadMember(field));
        return pvxs::TypeDef(pvxs::TypeCode::Struct, std::string(), members);
    }

    pvxs::Value makePayload(const std::vector<EventFieldValue> &values) const
    {
        if (values.size() != fields.size())
            throw std::runtime_error("OPC UA event field count does not match configured payload");

        auto payload = payloadType.create();
        for (std::size_t i = 0; i < fields.size(); i++) {
            pvxs::Value member = payload[fields[i].name];
            switch (fields[i].type) {
            case EventFieldType::boolean:
                member.from(values[i].booleanValue);
                break;
            case EventFieldType::int32:
                member.from(values[i].int32Value);
                break;
            case EventFieldType::int64:
                member.from(values[i].int64Value);
                break;
            case EventFieldType::doublePrecision:
                member.from(values[i].doubleValue);
                break;
            case EventFieldType::string:
                member.from(values[i].stringValue);
                break;
            }
        }
        return payload;
    }

    void post(const std::vector<EventFieldValue> &values)
    {
        auto update = ntUnionType.create();
        update["descriptor"].from(std::string("OPC UA event"));
        setTimeStamp(update);
        update["value"].from(makePayload(values));
        sharedPV.post(update);
    }
};

EventPublisher::EventPublisher(const std::string &name, const std::vector<EventFieldInfo> &fields)
    : impl(new Impl(name, fields))
{}

EventPublisher::~EventPublisher() = default;

void EventPublisher::post(const std::vector<EventFieldValue> &values)
{
    impl->post(values);
}

} // namespace DevOpcua
