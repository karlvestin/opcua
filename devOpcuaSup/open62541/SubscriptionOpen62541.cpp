/*************************************************************************\
* Copyright (c) 2018-2021 ITER Organization.
* This module is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 *  Author: Dirk Zimoch <dirk.zimoch@psi.ch>
 *
 *  based on the UaSdk implementation by Ralph Lange <ralph.lange@gmx.de>
 */

#define epicsExportSharedSymbols
#include "SubscriptionOpen62541.h"
#include "ItemOpen62541.h"
#include "OpcuaRegistry.h"
#include "RecordConnector.h"
#include "devOpcua.h"

#include <errlog.h>

#include <open62541/client_subscriptions.h>

#include <iostream>
#include <cmath>
#include <limits>
#include <string>
#include <map>
#include <algorithm>
#include <vector>

// Note: No guard needed for UA_Client_* functions calls because SubscriptionOpen62541 methods
// are either called by UA_Client_run_iterate via SessionOpen62541::connectionStatusChanged
// or via guarded Session methods

namespace DevOpcua {

namespace {

bool
eventVariantToNumber(const UA_Variant &value, long double &number)
{
    if (!UA_Variant_isScalar(&value) || !value.type || !value.data)
        return false;

    switch (value.type->typeKind) {
    case UA_DATATYPEKIND_BOOLEAN: number = *static_cast<const UA_Boolean *>(value.data); return true;
    case UA_DATATYPEKIND_SBYTE: number = *static_cast<const UA_SByte *>(value.data); return true;
    case UA_DATATYPEKIND_BYTE: number = *static_cast<const UA_Byte *>(value.data); return true;
    case UA_DATATYPEKIND_INT16: number = *static_cast<const UA_Int16 *>(value.data); return true;
    case UA_DATATYPEKIND_UINT16: number = *static_cast<const UA_UInt16 *>(value.data); return true;
    case UA_DATATYPEKIND_INT32: number = *static_cast<const UA_Int32 *>(value.data); return true;
    case UA_DATATYPEKIND_UINT32: number = *static_cast<const UA_UInt32 *>(value.data); return true;
    case UA_DATATYPEKIND_INT64: number = *static_cast<const UA_Int64 *>(value.data); return true;
    case UA_DATATYPEKIND_UINT64: number = *static_cast<const UA_UInt64 *>(value.data); return true;
    case UA_DATATYPEKIND_FLOAT: number = *static_cast<const UA_Float *>(value.data); return true;
    case UA_DATATYPEKIND_DOUBLE: number = *static_cast<const UA_Double *>(value.data); return true;
    case UA_DATATYPEKIND_ENUM: number = *static_cast<const UA_Int32 *>(value.data); return true;
    default: return false;
    }
}

bool
convertEventField(const EventFieldInfo &field, const UA_Variant &value, EventFieldValue &result)
{
    if (!UA_Variant_isScalar(&value) || !value.type || !value.data)
        return false;

    if (field.type == EventFieldType::string) {
        if (value.type == &UA_TYPES[UA_TYPES_STRING]) {
            const UA_String &text = *static_cast<const UA_String *>(value.data);
            if (text.length)
                result.stringValue.assign(reinterpret_cast<const char *>(text.data), text.length);
            else
                result.stringValue.clear();
            return true;
        }
        if (value.type == &UA_TYPES[UA_TYPES_LOCALIZEDTEXT]) {
            const UA_LocalizedText &text = *static_cast<const UA_LocalizedText *>(value.data);
            if (text.text.length)
                result.stringValue.assign(reinterpret_cast<const char *>(text.text.data), text.text.length);
            else
                result.stringValue.clear();
            return true;
        }
        return false;
    }

    if (field.type == EventFieldType::boolean) {
        if (value.type != &UA_TYPES[UA_TYPES_BOOLEAN])
            return false;
        result.booleanValue = *static_cast<const UA_Boolean *>(value.data) != 0;
        return true;
    }

    long double number;
    if (!eventVariantToNumber(value, number) || !std::isfinite(number))
        return false;

    switch (field.type) {
    case EventFieldType::int32:
        if (number < std::numeric_limits<std::int32_t>::min() ||
                number > std::numeric_limits<std::int32_t>::max())
            return false;
        result.int32Value = static_cast<std::int32_t>(number);
        return true;
    case EventFieldType::int64:
        if (number < static_cast<long double>(std::numeric_limits<std::int64_t>::min()) ||
                number > static_cast<long double>(std::numeric_limits<std::int64_t>::max()))
            return false;
        result.int64Value = static_cast<std::int64_t>(number);
        return true;
    case EventFieldType::doublePrecision:
        result.doubleValue = static_cast<double>(number);
        return true;
    case EventFieldType::boolean:
    case EventFieldType::string:
        break;
    }
    return false;
}

void
publishEventFields(ItemOpen62541 &item, size_t count, UA_Variant *values)
{
    const auto &fields = item.linkinfo.eventFields;
    if (fields.empty())
        return;
    if (count != fields.size() + 1 || !values) {
        errlogPrintf("%s: event notification field count does not match configured payload\n",
                     item.recConnector->getRecordName());
        return;
    }

    std::vector<EventFieldValue> converted(fields.size());
    for (size_t i = 0; i < fields.size(); i++) {
        if (!convertEventField(fields[i], values[i + 1], converted[i])) {
            errlogPrintf("%s: cannot convert OPC UA event field '%s' to configured PVA type\n",
                         item.recConnector->getRecordName(), fields[i].name.c_str());
            return;
        }
    }

    try {
        item.recConnector->publishEventFields(converted);
    } catch (const std::exception &e) {
        errlogPrintf("%s: failed to publish OPC UA event payload: %s\n",
                     item.recConnector->getRecordName(), e.what());
    }
}

} // namespace

Registry<SubscriptionOpen62541> SubscriptionOpen62541::subscriptions;

SubscriptionOpen62541::SubscriptionOpen62541 (const std::string &name, SessionOpen62541 &session,
                                              const double publishingInterval)
    : Subscription(name)
    , session(session)
    //TODO: add runtime support for subscription enable/disable
    , requestedSettings(UA_CreateSubscriptionRequest_default())
    , enable(true)
{
    UA_CreateSubscriptionResponse_init(&subscriptionSettings);
    // keep the default timeout
    double deftimeout = requestedSettings.requestedPublishingInterval * requestedSettings.requestedLifetimeCount;
    subscriptionSettings.revisedPublishingInterval = requestedSettings.requestedPublishingInterval = publishingInterval;
    subscriptionSettings.revisedLifetimeCount = requestedSettings.requestedLifetimeCount = static_cast<UA_UInt32>(deftimeout / publishingInterval);

    subscriptions.insert({name, this});
    session.subscriptions[name] = this;
}

void SubscriptionOpen62541::setOption(const std::string &name, const std::string &value)
{
    if (debug || name == "debug")
        std::cerr << "Subscription " << this->name
                  << ": setting option " << name
                  << " to " << value
                  << std::endl;

    if (name == "debug") {
        unsigned long ul = std::strtoul(value.c_str(), nullptr, 0);
        debug = ul;
    } else if (name == "priority") {
        unsigned long ul = std::strtoul(value.c_str(), nullptr, 0);
        if (ul > 255ul)
            errlogPrintf("option '%s' value out of range - ignored\n", name.c_str());
        else
            requestedSettings.priority = static_cast<UA_Byte>(ul);
    } else {
        errlogPrintf("unknown option '%s' - ignored\n", name.c_str());
    }
}

void
SubscriptionOpen62541::show (int level) const
{
    std::cout << "subscription=" << name
              << " session="     << session.getName()
              << " interval="    << subscriptionSettings.revisedPublishingInterval
              << "("             << requestedSettings.requestedPublishingInterval  << ")"
              << " prio="        << static_cast<int>(requestedSettings.priority)
              << " enable="    "?" // << (puasubscription ? (puasubscription->publishingEnabled() ? "y" : "n") : "?")
              << "(" << (enable ? "Y" : "N") << ")"
              << " debug=" << debug
              << " items=" << items.size()
              << std::endl;

    if (level >= 1) {
        for (auto &it : items) {
            it->show(level-1);
        }
    }
}

void
SubscriptionOpen62541::showAll (int level)
{
    std::cout << "OPC UA: "
              << subscriptions.size() << " subscription(s) configured"
              << std::endl;
    if (level >= 1) {
        for (auto &it : subscriptions) {
            it.second->show(level-1);
        }
    }
}

Session &
SubscriptionOpen62541::getSession () const
{
    return static_cast<Session &>(session);
}


SessionOpen62541 &
SubscriptionOpen62541::getSessionOpen62541 () const
{
    return session;
}

void
SubscriptionOpen62541::create ()
{
    subscriptionSettings = UA_Client_Subscriptions_create(session.client,
        requestedSettings, this, [] (UA_Client *client, UA_UInt32 subscriptionId,
            void *context, UA_StatusChangeNotification *notification) {
                static_cast<SubscriptionOpen62541*>(context)->
                    subscriptionStatusChanged(notification->status);
            }, NULL);
    if (subscriptionSettings.responseHeader.serviceResult != UA_STATUSCODE_GOOD) {
        errlogPrintf("OPC UA subscription %s: createSubscription on session %s failed (%s)\n",
                    name.c_str(), session.getName().c_str(),
                    UA_StatusCode_name(subscriptionSettings.responseHeader.serviceResult));
    } else {
        if (debug)
            errlogPrintf("OPC UA subscription %s on session %s created (%s)\n",
                    name.c_str(), session.getName().c_str(),
                    UA_StatusCode_name(subscriptionSettings.responseHeader.serviceResult));
    }
}

void
SubscriptionOpen62541::addMonitoredItems ()
{
    UA_UInt32 i;
    UA_MonitoredItemCreateRequest monitoredItemCreateRequest;
    UA_MonitoredItemCreateResult monitoredItemCreateResult;
    UA_DataChangeFilter dataChangeFilter;
    UA_StatusCode lastStatus = UA_STATUSCODE_GOOD;

    if (items.size()) {
        monitoredItemCreateResult.statusCode = UA_STATUSCODE_GOOD; // suppress compiler warning
        i = 0;
        for (auto &it : items) {
            UA_MonitoredItemCreateRequest_init(&monitoredItemCreateRequest);
            monitoredItemCreateRequest.itemToMonitor.nodeId = it->getNodeId();
            monitoredItemCreateRequest.itemToMonitor.attributeId = UA_ATTRIBUTEID_VALUE;
            monitoredItemCreateRequest.monitoringMode = UA_MONITORINGMODE_REPORTING;
            monitoredItemCreateRequest.requestedParameters.clientHandle = i;
            monitoredItemCreateRequest.requestedParameters.samplingInterval = it->linkinfo.samplingInterval;
            monitoredItemCreateRequest.requestedParameters.queueSize = it->linkinfo.queueSize;
            monitoredItemCreateRequest.requestedParameters.discardOldest = it->linkinfo.discardOldest;
            if (!it->linkinfo.isEvent && it->linkinfo.deadband > 0.0) {
                UA_DataChangeFilter_init(&dataChangeFilter);
                dataChangeFilter.deadbandType = UA_DEADBANDTYPE_ABSOLUTE;
                dataChangeFilter.deadbandValue = it->linkinfo.deadband;
                dataChangeFilter.trigger = UA_DATACHANGETRIGGER_STATUSVALUE;
                UA_ExtensionObject *filter = &monitoredItemCreateRequest.requestedParameters.filter;
                filter->content.decoded.data = &dataChangeFilter;
                filter->content.decoded.type = &UA_TYPES[UA_TYPES_DATACHANGEFILTER];
                filter->encoding = UA_EXTENSIONOBJECT_DECODED;
            }
            if (it->linkinfo.isEvent) {
                monitoredItemCreateRequest.itemToMonitor.attributeId = UA_ATTRIBUTEID_EVENTNOTIFIER;
                monitoredItemCreateRequest.requestedParameters.samplingInterval = 0.0;
                const size_t selectedCount = it->linkinfo.eventFields.size() + 1;
                auto selectClauses = static_cast<UA_SimpleAttributeOperand *>(
                    UA_Array_new(selectedCount, &UA_TYPES[UA_TYPES_SIMPLEATTRIBUTEOPERAND]));
                for (size_t selectIndex = 0; selectIndex < selectedCount; selectIndex++) {
                    UA_SimpleAttributeOperand_init(&selectClauses[selectIndex]);
                    selectClauses[selectIndex].typeDefinitionId = UA_NODEID_NUMERIC(0, UA_NS0ID_BASEEVENTTYPE);
                    selectClauses[selectIndex].browsePathSize = 1;
                    selectClauses[selectIndex].browsePath = static_cast<UA_QualifiedName *>(
                        UA_Array_new(1, &UA_TYPES[UA_TYPES_QUALIFIEDNAME]));
                    UA_QualifiedName_init(&selectClauses[selectIndex].browsePath[0]);
                    if (selectIndex == 0) {
                        selectClauses[selectIndex].browsePath[0] = UA_QUALIFIEDNAME_ALLOC(0, "EventId");
                    } else {
                        const EventFieldInfo &field = it->linkinfo.eventFields[selectIndex - 1];
                        selectClauses[selectIndex].browsePath[0].namespaceIndex = field.namespaceIndex;
                        selectClauses[selectIndex].browsePath[0].name = UA_STRING_ALLOC(field.browseName.c_str());
                    }
                    selectClauses[selectIndex].attributeId = UA_ATTRIBUTEID_VALUE;
                }
                UA_EventFilter eventFilter;
                UA_EventFilter_init(&eventFilter);
                eventFilter.selectClausesSize = selectedCount;
                eventFilter.selectClauses = selectClauses;

                UA_NodeId eventTypeId = it->linkinfo.eventTypeIdentifierIsNumeric
                    ? UA_NODEID_NUMERIC(it->linkinfo.eventTypeNamespaceIndex,
                                        it->linkinfo.eventTypeIdentifierNumber)
                    : UA_NODEID_STRING(it->linkinfo.eventTypeNamespaceIndex,
                                       const_cast<char *>(it->linkinfo.eventTypeIdentifierString.c_str()));
                UA_LiteralOperand typeOperand;
                UA_LiteralOperand_init(&typeOperand);
                UA_Variant_setScalar(&typeOperand.value, &eventTypeId, &UA_TYPES[UA_TYPES_NODEID]);
                UA_ExtensionObject typeOperandExtension;
                UA_ExtensionObject_init(&typeOperandExtension);
                typeOperandExtension.encoding = UA_EXTENSIONOBJECT_DECODED_NODELETE;
                typeOperandExtension.content.decoded.type = &UA_TYPES[UA_TYPES_LITERALOPERAND];
                typeOperandExtension.content.decoded.data = &typeOperand;
                UA_ContentFilterElement typeFilterElement;
                UA_ContentFilterElement_init(&typeFilterElement);
                typeFilterElement.filterOperator = UA_FILTEROPERATOR_OFTYPE;
                typeFilterElement.filterOperandsSize = 1;
                typeFilterElement.filterOperands = &typeOperandExtension;
                eventFilter.whereClause.elementsSize = 1;
                eventFilter.whereClause.elements = &typeFilterElement;

                auto filter = &monitoredItemCreateRequest.requestedParameters.filter;
                filter->encoding = UA_EXTENSIONOBJECT_DECODED_NODELETE;
                filter->content.decoded.type = &UA_TYPES[UA_TYPES_EVENTFILTER];
                filter->content.decoded.data = &eventFilter;
                monitoredItemCreateResult = UA_Client_MonitoredItems_createEvent(
                    session.client, subscriptionSettings.subscriptionId, UA_TIMESTAMPSTORETURN_NEITHER,
                    monitoredItemCreateRequest, it,
                    [] (UA_Client *, UA_UInt32, void *, UA_UInt32, void *context,
                        size_t fieldsSize, UA_Variant *fields) {
                        auto item = static_cast<ItemOpen62541*>(context);
                        publishEventFields(*item, fieldsSize, fields);
                        item->setIncomingEvent(ProcessReason::incomingData);
                        item->recConnector->requestRecordProcessing(ProcessReason::incomingData);
                    }, nullptr);
                UA_Array_delete(selectClauses, selectedCount, &UA_TYPES[UA_TYPES_SIMPLEATTRIBUTEOPERAND]);
            } else {
                monitoredItemCreateResult = UA_Client_MonitoredItems_createDataChange(
                    session.client, subscriptionSettings.subscriptionId, UA_TIMESTAMPSTORETURN_BOTH,
                    monitoredItemCreateRequest, it, [] (UA_Client *client, UA_UInt32 subId, void *subContext,
                             UA_UInt32 monId, void *monContext, UA_DataValue *value) {
                                static_cast<SubscriptionOpen62541*>(subContext)->
                                    dataChange(monId, *static_cast<ItemOpen62541*>(monContext), value);
                             }, nullptr /* deleteCallback */);
            }
            if (monitoredItemCreateResult.statusCode == UA_STATUSCODE_GOOD) {
                if (it->linkinfo.isEvent) {
                    it->setLastStatus(UA_STATUSCODE_GOOD);
                    it->setState(ConnectionStatus::up);
                }
                it->setRevisedSamplingInterval(monitoredItemCreateResult.revisedSamplingInterval);
                it->setRevisedQueueSize(monitoredItemCreateResult.revisedQueueSize);
                if (debug >= 5) {
                    std::cout << "** OPC UA record " << it->recConnector->getRecordName()
                              << " monitored item " << monitoredItemCreateRequest.itemToMonitor.nodeId
                              << " succeeded with id " << monitoredItemCreateResult.monitoredItemId
                              << " revised sampling interval " << monitoredItemCreateResult.revisedSamplingInterval
                              << " revised queue size " << monitoredItemCreateResult.revisedQueueSize
                              << std::endl;
                }
            } else {
                std::cerr << "OPC UA record " << it->recConnector->getRecordName()
                          << " monitored item " << monitoredItemCreateRequest.itemToMonitor.nodeId
                          << " failed with error " << UA_StatusCode_name(monitoredItemCreateResult.statusCode)
                          << std::endl;
                it->setIncomingEvent(ProcessReason::connectionLoss);
            }
            lastStatus = monitoredItemCreateResult.statusCode;
            UA_MonitoredItemCreateResult_clear(&monitoredItemCreateResult);
            i++;
        }
        if (debug)
            std::cout << "Subscription " << name << "@" << session.getName()
                      << ": created " << items.size() << " monitored items ("
                      << UA_StatusCode_name(lastStatus) << ")" << std::endl;
    }
}

void
SubscriptionOpen62541::clear ()
{
    if(session.client)
        UA_Client_Subscriptions_deleteSingle(session.client, subscriptionSettings.subscriptionId);
}

void
SubscriptionOpen62541::addItemOpen62541 (ItemOpen62541 *item)
{
    items.push_back(item);
}

void
SubscriptionOpen62541::removeItemOpen62541 (ItemOpen62541 *item)
{
    auto it = std::find(items.begin(), items.end(), item);
    if (it != items.end())
        items.erase(it);
}


// callbacks

void
SubscriptionOpen62541::subscriptionStatusChanged (UA_StatusCode status)
{
    errlogPrintf("Subscription %s status changed to %s\n",
        name.c_str(), UA_StatusCode_name(status));
}

void
SubscriptionOpen62541::dataChange (UA_UInt32 monitorId, ItemOpen62541 &item, UA_DataValue *value)
{
    if (debug >= 5) {
        std::cout << "** Subscription " << name
                  << "@" << session.getName()
                  << ": (dataChange) getting data for item " << monitorId
                  << " " << item.getNodeId();
        if (item.isRegistered() && ! item.linkinfo.identifierIsNumeric)
            std::cout << "/" << item.linkinfo.identifierString;
        std::cout << " = " << value->value << std::endl;
    }
    item.setIncomingData(*value, ProcessReason::incomingData);
}

} // namespace DevOpcua
