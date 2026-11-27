/*************************************************************************\
* Copyright (c) 2018-2021 ITER Organization.
* This module is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 *  Author: Ralph Lange <ralph.lange@gmx.de>
 *
 *  based on prototype work by Bernhard Kuner <bernhard.kuner@helmholtz-berlin.de>
 *  and example code from the Unified Automation C++ Based OPC UA Client SDK
 */

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#endif

#include <uaclientsdk.h>
#include <uasession.h>
#include <uavariant.h>
#include <uacontentfilter.h>
#include <uaeventfilter.h>
#include <uaqualifiedname.h>
#include <opcua_identifiers.h>
#include <opcua_types.h>

#include <errlog.h>
#include <epicsThread.h>
#include <epicsEvent.h>

#define epicsExportSharedSymbols
#include "DataElementUaSdk.h"
#include "OpcuaRegistry.h"
#include "RecordConnector.h"
#include "SubscriptionUaSdk.h"
#include "devOpcua.h"

namespace DevOpcua {

using namespace UaClientSdk;

namespace {

bool
convertEventField(const EventFieldInfo &field, const OpcUa_Variant &rawValue, EventFieldValue &result)
{
    UaVariant value(rawValue);
    if (value.isEmpty() || value.isArray() || value.isMatrix())
        return false;

    switch (field.type) {
    case EventFieldType::boolean: {
        OpcUa_Boolean converted = OpcUa_False;
        if (OpcUa_IsBad(value.toBool(converted)))
            return false;
        result.booleanValue = converted != OpcUa_False;
        return true;
    }
    case EventFieldType::int32:
        return OpcUa_IsGood(value.toInt32(result.int32Value));
    case EventFieldType::int64:
        return OpcUa_IsGood(value.toInt64(result.int64Value));
    case EventFieldType::doublePrecision:
        return OpcUa_IsGood(value.toDouble(result.doubleValue));
    case EventFieldType::string: {
        const OpcUa_Variant *variant = value;
        const OpcUa_String *text = nullptr;
        if (value.type() == OpcUaType_String)
            text = &variant->Value.String;
        else if (value.type() == OpcUaType_LocalizedText)
            text = &variant->Value.LocalizedText.Text;
        if (!text)
            return false;
        if (text->Length > 0)
            result.stringValue.assign(reinterpret_cast<const char *>(text->Data), text->Length);
        else
            result.stringValue.clear();
        return true;
    }
    }
    return false;
}

void
publishEventFields(ItemUaSdk &item, const OpcUa_EventFieldList &event)
{
    const auto &fields = item.linkinfo.eventFields;
    if (fields.empty())
        return;
    if (event.NoOfEventFields != static_cast<OpcUa_Int32>(fields.size() + 1) || !event.EventFields) {
        errlogPrintf("%s: event notification field count does not match configured payload\n",
                     item.recConnector->getRecordName());
        return;
    }

    std::vector<EventFieldValue> converted(fields.size());
    for (size_t i = 0; i < fields.size(); i++) {
        if (!convertEventField(fields[i], event.EventFields[i + 1], converted[i])) {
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

Registry<SubscriptionUaSdk> SubscriptionUaSdk::subscriptions;

SubscriptionUaSdk::SubscriptionUaSdk (const std::string &name, SessionUaSdk *session,
                                      const double publishingInterval)
    : Subscription(name)
    , puasubscription(nullptr)
    , psessionuasdk(session)
    //TODO: add runtime support for subscription enable/disable
    , enable(true)
{
    // keep the default timeout
    double deftimeout = subscriptionSettings.publishingInterval * subscriptionSettings.lifetimeCount;
    subscriptionSettings.publishingInterval = requestedSettings.publishingInterval = publishingInterval;
    subscriptionSettings.lifetimeCount = requestedSettings.lifetimeCount = static_cast<OpcUa_UInt32>(deftimeout / publishingInterval);

    subscriptions.insert({name, this});
    psessionuasdk->subscriptions[name] = this;
}

void SubscriptionUaSdk::setOption(const std::string &name, const std::string &value)
{
    if (debug || name == "debug")
        std::cerr << "Subscription " << this->name << ": setting option " << name << " to " << value
                  << std::endl;

    if (name == "debug") {
        unsigned long ul = std::strtoul(value.c_str(), nullptr, 0);
        debug = ul;
    } else if (name == "priority") {
        unsigned long ul = std::strtoul(value.c_str(), nullptr, 0);
        if (ul > 255ul)
            errlogPrintf("option '%s' value out of range - ignored\n", name.c_str());
        else
            subscriptionSettings.priority = requestedSettings.priority = static_cast<OpcUa_Byte>(ul);
    } else {
        errlogPrintf("unknown option '%s' - ignored\n", name.c_str());
    }
}

void
SubscriptionUaSdk::show (int level) const
{
    std::cout << "subscription=" << name
              << " session="     << psessionuasdk->getName()
              << " interval=";
    if (puasubscription)
        std::cout << puasubscription->publishingInterval();
    else
        std::cout << "?";
    std::cout << "(" << requestedSettings.publishingInterval << ")"
              << " prio=";
    if (puasubscription)
        std::cout << static_cast<int>(puasubscription->priority());
    else
        std::cout << "?";
    std::cout << "(" << static_cast<int>(requestedSettings.priority) << ")"
              << " enable=" << (puasubscription ? (puasubscription->publishingEnabled() ? "y" : "n") : "?")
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
SubscriptionUaSdk::showAll (int level)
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
SubscriptionUaSdk::getSession () const
{
    return static_cast<Session &>(*psessionuasdk);
}


SessionUaSdk &
SubscriptionUaSdk::getSessionUaSdk () const
{
    return *psessionuasdk;
}

void
SubscriptionUaSdk::create ()
{
    UaStatus status;
    ServiceSettings serviceSettings;

    status = psessionuasdk->puasession->createSubscription(
                serviceSettings,
                this,
                0,
                subscriptionSettings,
                enable,
                &puasubscription);

    if (status.isBad()) {
        errlogPrintf("OPC UA subscription %s: createSubscription on session %s failed (%s)\n",
                     name.c_str(), psessionuasdk->getName().c_str(), status.toString().toUtf8());
    } else {
        if (debug)
            errlogPrintf("OPC UA subscription %s on session %s created (%s)\n",
                         name.c_str(), psessionuasdk->getName().c_str(), status.toString().toUtf8());
    }
}

void
SubscriptionUaSdk::addMonitoredItems ()
{
    UaStatus status;
    ServiceSettings serviceSettings;
    OpcUa_UInt32 i;
    UaMonitoredItemCreateRequests monitoredItemCreateRequests;
    UaMonitoredItemCreateResults monitoredItemCreateResults;

    if (items.size()) {
        monitoredItemCreateRequests.create(static_cast<OpcUa_UInt32>(items.size()));
        i = 0;
        for (auto &it : items) {
            it->getNodeId().copyTo(&monitoredItemCreateRequests[i].ItemToMonitor.NodeId);
            monitoredItemCreateRequests[i].ItemToMonitor.AttributeId = OpcUa_Attributes_Value;
            monitoredItemCreateRequests[i].MonitoringMode = OpcUa_MonitoringMode_Reporting;
            monitoredItemCreateRequests[i].RequestedParameters.ClientHandle = i;
            monitoredItemCreateRequests[i].RequestedParameters.SamplingInterval = it->linkinfo.samplingInterval;
            monitoredItemCreateRequests[i].RequestedParameters.QueueSize = it->linkinfo.queueSize;
            monitoredItemCreateRequests[i].RequestedParameters.DiscardOldest = it->linkinfo.discardOldest;
            if (it->linkinfo.isEvent) {
                monitoredItemCreateRequests[i].ItemToMonitor.AttributeId = OpcUa_Attributes_EventNotifier;
                monitoredItemCreateRequests[i].RequestedParameters.SamplingInterval = 0.0;
                OpcUa_UInt32 selectedCount = static_cast<OpcUa_UInt32>(it->linkinfo.eventFields.size() + 1);
                UaSimpleAttributeOperand operand;
                operand.setTypeId(UaNodeId(OpcUaId_BaseEventType, 0));
                operand.setBrowsePathElement(0, UaQualifiedName("EventId", 0), selectedCount);
                operand.setAttributeId(OpcUa_Attributes_Value);
                UaEventFilter eventFilter;
                eventFilter.setSelectClauseElement(0, operand, selectedCount);
                for (OpcUa_UInt32 fieldIndex = 0; fieldIndex < it->linkinfo.eventFields.size(); fieldIndex++) {
                    const EventFieldInfo &field = it->linkinfo.eventFields[fieldIndex];
                    UaSimpleAttributeOperand fieldOperand;
                    fieldOperand.setTypeId(UaNodeId(OpcUaId_BaseEventType, 0));
                    fieldOperand.setBrowsePathElement(0,
                        UaQualifiedName(field.browseName.c_str(), field.namespaceIndex), 1);
                    fieldOperand.setAttributeId(OpcUa_Attributes_Value);
                    eventFilter.setSelectClauseElement(fieldIndex + 1, fieldOperand, selectedCount);
                }
                UaNodeId eventTypeId = it->linkinfo.eventTypeIdentifierIsNumeric
                    ? UaNodeId(it->linkinfo.eventTypeIdentifierNumber,
                               it->linkinfo.eventTypeNamespaceIndex)
                    : UaNodeId(it->linkinfo.eventTypeIdentifierString.c_str(),
                               it->linkinfo.eventTypeNamespaceIndex);
                UaLiteralOperand* typeOperand = new UaLiteralOperand();
                typeOperand->setLiteralValue(UaVariant(eventTypeId));
                UaContentFilterElement* typeFilterElement = new UaContentFilterElement();
                typeFilterElement->setFilterOperator(OpcUa_FilterOperator_OfType);
                typeFilterElement->setFilterOperand(0, typeOperand, 1);
                UaContentFilter* whereClause = new UaContentFilter();
                whereClause->setContentFilterElement(0, typeFilterElement, 1);
                eventFilter.setWhereClause(whereClause);
                eventFilter.detachFilter(monitoredItemCreateRequests[i].RequestedParameters.Filter);
            } else if (it->linkinfo.deadband > 0.0) {
#ifdef _WIN32
                errlogPrintf("OPC UA subscription %s@%s: deadband not implemented for UA SDK on Windows\n",
                    name.c_str(), psessionuasdk->getName().c_str());
#else
                OpcUa_DataChangeFilter* pDataChangeFilter = NULL;
                status = OpcUa_EncodeableObject_CreateExtension(
                    &OpcUa_DataChangeFilter_EncodeableType,
                    &monitoredItemCreateRequests[i].RequestedParameters.Filter,
                    (OpcUa_Void**)&pDataChangeFilter);
                if (status.isBad()) {
                    errlogPrintf("OPC UA subscription %s@%s: cannot create deadband filter: %s\n",
                    name.c_str(), psessionuasdk->getName().c_str(), status.toString().toUtf8());
                } else {
                    pDataChangeFilter->DeadbandType = OpcUa_DeadbandType_Absolute;
                    pDataChangeFilter->DeadbandValue = it->linkinfo.deadband;
                    pDataChangeFilter->Trigger = OpcUa_DataChangeTrigger_StatusValue;
                }
#endif
            }
            i++;
        }

        status = puasubscription->createMonitoredItems(
                    serviceSettings,               // Use default settings
                    OpcUa_TimestampsToReturn_Both, // Select timestamps to return
                    monitoredItemCreateRequests,   // monitored items to create
                    monitoredItemCreateResults);   // Returned monitored items create result

        if (status.isBad()) {
            errlogPrintf("OPC UA subscription %s@%s: createMonitoredItems failed with status %s\n",
                         name.c_str(), psessionuasdk->getName().c_str(), status.toString().toUtf8());
            for (auto item : items) {
                if (item->linkinfo.isEvent) {
                    item->setState(ConnectionStatus::down);
                    item->setIncomingEvent(ProcessReason::connectionLoss);
                }
            }
        } else {
            for (i = 0; i < items.size(); i++) {
                items[i]->setRevisedSamplingInterval(monitoredItemCreateResults[i].RevisedSamplingInterval);
                items[i]->setRevisedQueueSize(monitoredItemCreateResults[i].RevisedQueueSize);
            }
            if (debug)
                std::cout << "Subscription " << name << "@" << psessionuasdk->getName()
                          << ": created " << items.size() << " monitored items ("
                          << status.toString().toUtf8() << ")" << std::endl;
            for (i = 0; i < items.size(); i++) {
                if (OpcUa_IsGood(monitoredItemCreateResults[i].StatusCode)) {
                    if (items[i]->linkinfo.isEvent) {
                        items[i]->setLastStatus(monitoredItemCreateResults[i].StatusCode);
                        items[i]->setState(ConnectionStatus::up);
                    }
                    if (debug >= 5)
                        std::cout << "** OPC UA record " << items[i]->recConnector->getRecordName()
                                  << " monitored item " << UaNodeId(monitoredItemCreateRequests[i].ItemToMonitor.NodeId).toXmlString().toUtf8()
                                  << " succeeded with id " << monitoredItemCreateResults[i].MonitoredItemId
                                  << " revised sampling interval " << monitoredItemCreateResults[i].RevisedSamplingInterval
                                  << " revised queue size " << monitoredItemCreateResults[i].RevisedQueueSize
                                  << std::endl;
                } else {
                    errlogPrintf("OPC UA record %s monitored item %s failed with error %s\n",
                        items[i]->recConnector->getRecordName(),
                        UaNodeId(monitoredItemCreateRequests[i].ItemToMonitor.NodeId).toXmlString().toUtf8(),
                        UaStatus(monitoredItemCreateResults[i].StatusCode).toString().toUtf8());
                    items[i]->setIncomingEvent(ProcessReason::connectionLoss);
                    if (items[i]->linkinfo.isEvent)
                        items[i]->setState(ConnectionStatus::down);
                }
            }
        }
    }
}

void
SubscriptionUaSdk::clear ()
{
    puasubscription = nullptr;
}

void
SubscriptionUaSdk::addItemUaSdk (ItemUaSdk *item)
{
    items.push_back(item);
}

void
SubscriptionUaSdk::removeItemUaSdk (ItemUaSdk *item)
{
    auto it = std::find(items.begin(), items.end(), item);
    if (it != items.end())
        items.erase(it);
}


// UaSubscriptionCallback interface

void
SubscriptionUaSdk::subscriptionStatusChanged (OpcUa_UInt32 clientSubscriptionHandle,
                                              const UaStatus& status)
{}

void
SubscriptionUaSdk::dataChange (OpcUa_UInt32 clientSubscriptionHandle,
                               const UaDataNotifications& dataNotifications,
                               const UaDiagnosticInfos&   diagnosticInfos)
{
    OpcUa_UInt32 i;

    if (debug)
        std::cout << "Subscription " << name.c_str()
                  << "@" << psessionuasdk->getName()
                  << ": (dataChange) getting data for "
                  << dataNotifications.length() << " items" << std::endl;

    for (i = 0; i < dataNotifications.length(); i++) {
        ItemUaSdk *item = items[dataNotifications[i].ClientHandle];
        if (debug >= 5) {
            std::cout << "** Subscription " << name.c_str()
                      << "@" << psessionuasdk->getName()
                      << ": (dataChange) getting data for item " << dataNotifications[i].ClientHandle
                      << " (" << item->getNodeId().toXmlString().toUtf8();
            if (item->isRegistered() && ! item->linkinfo.identifierIsNumeric)
                std::cout << "/" << item->linkinfo.identifierString;
            std::cout << ")" << std::endl;
        }
        item->setIncomingData(dataNotifications[i].Value, ProcessReason::incomingData);
    }
}

void
SubscriptionUaSdk::newEvents (OpcUa_UInt32 clientSubscriptionHandle,
                              UaEventFieldLists& eventFieldList)
{
    for (OpcUa_UInt32 index = 0; index < eventFieldList.length(); index++) {
        OpcUa_UInt32 handle = eventFieldList[index].ClientHandle;
        if (handle >= items.size() || !items[handle]->linkinfo.isEvent) {
            errlogPrintf("OPC UA subscription %s@%s: event notification with invalid client handle %u\n",
                         name.c_str(), psessionuasdk->getName().c_str(), handle);
            continue;
        }
        ItemUaSdk *item = items[handle];
        publishEventFields(*item, eventFieldList[index]);
        item->setIncomingEvent(ProcessReason::incomingData);
        item->recConnector->requestRecordProcessing(ProcessReason::incomingData);
    }
}

} // namespace DevOpcua
