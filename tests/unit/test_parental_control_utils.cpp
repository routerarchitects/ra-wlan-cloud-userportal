/*
 * SPDX-License-Identifier: AGPL-3.0 OR LicenseRef-Commercial
 * Copyright (c) 2025 Infernet Systems Pvt Ltd
 * Portions copyright (c) Telecom Infra Project (TIP), BSD-3-Clause
 */

#include <algorithm>
#include <cctype>
#include <functional>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "Poco/JSON/Array.h"
#include "Poco/JSON/Object.h"
#include "Poco/JSON/Parser.h"
#include "Poco/Logger.h"
#include "Poco/Timespan.h"
#include "Poco/Timestamp.h"
#include "Poco/Net/HTTPServerParams.h"
#include "Poco/Net/SocketAddress.h"
#include "RESTAPI/RESTAPI_parental_control_utils.h"
#include "framework/RESTAPI_GenericServerAccounting.h"
#include "sdks/SDK_gw.h"
#include "sdks/SDK_nw_topology.h"
#include "sdks/SDK_prov.h"

namespace {

class TestFailure : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

void Expect(bool condition, const std::string &message) {
    if (!condition) {
        throw TestFailure(message);
    }
}

template <typename T, typename U> void ExpectEq(const T &actual, const U &expected, const std::string &message) {
    if (!(actual == expected)) {
        std::ostringstream os;
        os << message << " expected=" << expected << " actual=" << actual;
        throw TestFailure(os.str());
    }
}

Poco::JSON::Array::Ptr MakeStringArray(std::initializer_list<std::string> values) {
    auto arr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    for (const auto &value : values) {
        arr->add(value);
    }
    return arr;
}

Poco::JSON::Array::Ptr MakeIntArray(std::initializer_list<int> values) {
    auto arr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    for (int value : values) {
        arr->add(value);
    }
    return arr;
}

std::string StripMac(const std::string &value) {
    std::string result;
    for (char c : value) {
        if (c == ':' || c == '-' || c == '.') {
            continue;
        }
        result.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return result;
}

bool IsNormalizedMac(const std::string &value) {
    if (value.size() != 12) {
        return false;
    }
    return std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string MacWithColons(const std::string &value) {
    if (!IsNormalizedMac(value)) {
        return value;
    }
    std::ostringstream os;
    for (std::size_t i = 0; i < value.size(); i += 2) {
        if (i != 0) {
            os << ':';
        }
        os << value.substr(i, 2);
    }
    return os.str();
}

std::string FormatDate(const Poco::DateTime &value) {
    return Poco::DateTimeFormatter::format(value, "%Y-%m-%d");
}

std::string FormatIsoDateTime(const Poco::DateTime &value) {
    return Poco::DateTimeFormatter::format(value, "%Y-%m-%dT%H:%M:%S");
}

Poco::DateTime ShiftDateTime(const Poco::DateTime &value, int days, int hours = 0, int minutes = 0, int seconds = 0) {
    Poco::Timestamp ts = value.timestamp();
    ts += Poco::Timespan(days, hours, minutes, seconds, 0);
    return Poco::DateTime(ts);
}

class FakeHTTPServerParams final : public Poco::Net::HTTPServerParams {
  public:
    ~FakeHTTPServerParams() override = default;
};

class FakeResponse final : public Poco::Net::HTTPServerResponse {
  public:
    void sendContinue() override {}

    std::ostream &send() override {
        sent_ = true;
        return body_;
    }

    void sendFile(const std::string &, const std::string &) override { sent_ = true; }

    void sendBuffer(const void *buffer, std::size_t length) override {
        sent_ = true;
        body_.write(static_cast<const char *>(buffer), static_cast<std::streamsize>(length));
    }

    void redirect(const std::string &uri, HTTPStatus status = HTTP_FOUND) override {
        setStatus(status);
        set("Location", uri);
        sent_ = true;
    }

    void requireAuthentication(const std::string &realm) override {
        setStatus(HTTP_UNAUTHORIZED);
        set("WWW-Authenticate", realm);
        sent_ = true;
    }

    bool sent() const override { return sent_; }

    std::string body() const { return body_.str(); }

  private:
    bool sent_ = false;
    std::ostringstream body_;
};

class FakeRequest final : public Poco::Net::HTTPServerRequest {
  public:
    FakeRequest(const std::string &method, const std::string &uri, const std::string &body, FakeResponse &response)
        : bodyStream_(body), response_(response), clientAddress_("127.0.0.1", 1111), serverAddress_("127.0.0.1", 16006) {
        setMethod(method);
        setURI(uri);
        setVersion(Poco::Net::HTTPMessage::HTTP_1_1);
        if (!body.empty()) {
            setContentType("application/json");
            setContentLength(static_cast<int>(body.size()));
        }
    }

    std::istream &stream() override { return bodyStream_; }
    const Poco::Net::SocketAddress &clientAddress() const override { return clientAddress_; }
    const Poco::Net::SocketAddress &serverAddress() const override { return serverAddress_; }
    const Poco::Net::HTTPServerParams &serverParams() const override { return params_; }
    Poco::Net::HTTPServerResponse &response() const override { return response_; }
    bool secure() const override { return false; }

  private:
    std::istringstream bodyStream_;
    FakeResponse &response_;
    Poco::Net::SocketAddress clientAddress_;
    Poco::Net::SocketAddress serverAddress_;
    FakeHTTPServerParams params_;
};

class FakeRESTAPIHandler : public OpenWifi::RESTAPIHandler {
  public:
    FakeRESTAPIHandler(Poco::Logger &logger, Poco::Net::HTTPServerRequest *request, Poco::Net::HTTPServerResponse *response)
        : OpenWifi::RESTAPIHandler(
              OpenWifi::RESTAPIHandler::BindingMap{}, 
              logger, 
              std::vector<std::string>{"GET", "POST", "PUT", "DELETE"}, 
              GetServer(), 
              0, 
              false,
              true // AlwaysAuthorize
          ) {
        Request = request;
        Response = response;
    }
    void DoGet() override {}
    void DoDelete() override {}
    void DoPost() override {}
    void DoPut() override {}

  private:
    static OpenWifi::RESTAPI_GenericServerAccounting &GetServer() {
        static OpenWifi::RESTAPI_GenericServerAccounting server;
        return server;
    }
};


struct StubState {
    bool provGetDevicesOk = true;
    Poco::Net::HTTPResponse::HTTPStatus provStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr provResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    std::vector<std::pair<std::string, std::string>> subscriberDevices;

    bool inventoryOk = true;
    OpenWifi::ProvObjects::InventoryTag inventory;

    bool venueOk = true;
    Poco::Net::HTTPResponse::HTTPStatus venueStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr venueResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    OpenWifi::ProvObjects::Venue venue;

    bool venuesOk = true;
    Poco::Net::HTTPResponse::HTTPStatus venuesStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr venuesResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    OpenWifi::ProvObjects::VenueList venueList;

    bool locationOk = true;
    Poco::Net::HTTPResponse::HTTPStatus locationStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr locationResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    OpenWifi::ProvObjects::Location location;

    bool topologyOk = true;
    Poco::Net::HTTPResponse::HTTPStatus topologyStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr topologyResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    std::string lastBoardId;

    bool gatewayGetConfigOk = true;
    Poco::Net::HTTPResponse::HTTPStatus gatewayGetConfigStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr gatewayGetConfigResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());

    bool gatewayConfigureOk = true;
    Poco::Net::HTTPResponse::HTTPStatus gatewayConfigureStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr gatewayConfigureResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    std::string configuredSerial;
    Poco::JSON::Object::Ptr configuredObject;
    int gatewayConfigureCalls = 0;
};

StubState g_state;

void ResetStubs() {
    g_state = StubState{};
    g_state.inventory.venue = "venue-1";
    g_state.venue.boards = {"board-1"};
    g_state.venue.location = "loc-1";

    g_state.venueList.venues.clear();
    OpenWifi::ProvObjects::Venue v;
    v.location = "loc-1";
    g_state.venueList.venues.push_back(v);

    g_state.location.timezone = "UTC";

    auto configuration = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    configuration->set("existing", "value");
    auto gatewayObject = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    gatewayObject->set("configuration", configuration);
    g_state.gatewayGetConfigResponse = gatewayObject;
}

} // namespace


namespace OpenWifi::SDK::Prov::Subscriber {

bool GetDevices(RESTAPIHandler *, const std::string &, const std::string &, ProvObjects::SubscriberDeviceList &devList,
                Poco::Net::HTTPServerResponse::HTTPStatus &callStatus, Poco::JSON::Object::Ptr &callResponse) {
    callStatus = g_state.provStatus;
    callResponse = g_state.provResponse;
    devList.subscriberDevices.clear();
    for (const auto &entry : g_state.subscriberDevices) {
        ProvObjects::SubscriberDevice device;
        device.deviceGroup = entry.first;
        device.serialNumber = entry.second;
        devList.subscriberDevices.push_back(device);
    }
    return g_state.provGetDevicesOk;
}

} // namespace OpenWifi::SDK::Prov::Subscriber

namespace OpenWifi::SDK::Prov::Device {

bool Get(RESTAPIHandler *, const std::string &, ProvObjects::InventoryTag &device) {
    device = g_state.inventory;
    return g_state.inventoryOk;
}

} // namespace OpenWifi::SDK::Prov::Device

namespace OpenWifi::SDK::Prov::Venue {

bool Get(RESTAPIHandler *, const std::string &, ProvObjects::Venue &venue,
         Poco::Net::HTTPServerResponse::HTTPStatus &callStatus, Poco::JSON::Object::Ptr &callResponse) {
    venue = g_state.venue;
    callStatus = g_state.venueStatus;
    callResponse = g_state.venueResponse;
    return g_state.venueOk;
}

bool GetVenues(RESTAPIHandler *, const std::string &, ProvObjects::VenueList &venueList,
               Poco::Net::HTTPServerResponse::HTTPStatus &callStatus, Poco::JSON::Object::Ptr &callResponse) {
    venueList = g_state.venueList;
    callStatus = g_state.venuesStatus;
    callResponse = g_state.venuesResponse;
    return g_state.venuesOk;
}

} // namespace OpenWifi::SDK::Prov::Venue

namespace OpenWifi::SDK::Prov::Location {

bool Get(RESTAPIHandler *, const std::string &, ProvObjects::Location &location,
         Poco::Net::HTTPServerResponse::HTTPStatus &callStatus, Poco::JSON::Object::Ptr &callResponse) {
    location = g_state.location;
    callStatus = g_state.locationStatus;
    callResponse = g_state.locationResponse;
    return g_state.locationOk;
}

} // namespace OpenWifi::SDK::Prov::Location

namespace OpenWifi::SDK::GW::Device {

bool GetConfig(RESTAPIHandler *, const std::string &, Poco::Net::HTTPResponse::HTTPStatus &responseStatus,
               Poco::JSON::Object::Ptr &response) {
    responseStatus = g_state.gatewayGetConfigStatus;
    response = g_state.gatewayGetConfigResponse;
    return g_state.gatewayGetConfigOk;
}

bool Configure(RESTAPIHandler *, const std::string &mac, Poco::JSON::Object::Ptr &configuration,
               Poco::Net::HTTPResponse::HTTPStatus &responseStatus, Poco::JSON::Object::Ptr &response) {
    g_state.gatewayConfigureCalls++;
    g_state.configuredSerial = mac;
    g_state.configuredObject = configuration;
    responseStatus = g_state.gatewayConfigureStatus;
    response = g_state.gatewayConfigureResponse;
    return g_state.gatewayConfigureOk;
}

} // namespace OpenWifi::SDK::GW::Device

namespace OpenWifi::SDK::Topology {

bool Get(RESTAPIHandler *, const std::string &boardId, Poco::Net::HTTPServerResponse::HTTPStatus &callStatus,
         Poco::JSON::Object::Ptr &callResponse) {
    g_state.lastBoardId = boardId;
    callStatus = g_state.topologyStatus;
    callResponse = g_state.topologyResponse;
    return g_state.topologyOk;
}

} // namespace OpenWifi::SDK::Topology

#include "../../src/RESTAPI/RESTAPI_parental_control_utils.cpp"

namespace {

void TestParseTimeStringAcceptsMidnight() {
    int minuteOfDay = -1;
    Expect(OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(std::string("00:00")), minuteOfDay),
           "00:00 should parse");
    ExpectEq(minuteOfDay, 0, "midnight minute value");
}

void TestParseTimeStringAcceptsLastMinuteOfDay() {
    int minuteOfDay = -1;
    Expect(OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(std::string("23:59")), minuteOfDay),
           "23:59 should parse");
    ExpectEq(minuteOfDay, 1439, "23:59 minute value");
}

void TestParseTimeStringRejectsNonString() {
    int minuteOfDay = -1;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(7), minuteOfDay),
           "non-string time should fail");
}

void TestParseTimeStringRejectsMalformedString() {
    int minuteOfDay = -1;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(std::string("7:30")), minuteOfDay),
           "bad HH:MM formatting should fail");
}

void TestParseTimeStringRejectsHourOutOfRange() {
    int minuteOfDay = -1;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(std::string("24:00")), minuteOfDay),
           "24:00 should fail");
}

void TestParseTimeStringRejectsMinuteOutOfRange() {
    int minuteOfDay = -1;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ParseTimeString(Poco::Dynamic::Var(std::string("10:60")), minuteOfDay),
           "10:60 should fail");
}

void TestValidateWeekdaysAcceptsDistinctWeekdays() {
    Expect(OpenWifi::RESTAPI::ParentalControl::ValidateWeekdays(MakeIntArray({0, 2, 4, 6})),
           "distinct weekday values should pass");
}

void TestValidateWeekdaysRejectsEmptyArray() {
    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateWeekdays(Poco::JSON::Array::Ptr(new Poco::JSON::Array())),
           "empty weekday array should fail");
}

void TestValidateWeekdaysRejectsDuplicates() {
    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateWeekdays(MakeIntArray({1, 1, 2})),
           "duplicate weekday array should fail");
}

void TestValidateWeekdaysRejectsOutOfRangeValue() {
    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateWeekdays(MakeIntArray({0, 7})),
           "weekday outside 0..6 should fail");
}

void TestValidateWeekdaysRejectsNonIntegerValue() {
    auto arr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    arr->add("three");
    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateWeekdays(arr),
           "non-integer weekday entries should fail");
}

void TestResolveSubscriberTimezoneNoVenues() {
    ResetStubs();
    g_state.venueList.venues.clear();
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "empty venue list should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_BAD_REQUEST),
             "empty venue list should return 400");
}

void TestResolveSubscriberTimezoneMissingLocationId() {
    ResetStubs();
    g_state.venueList.venues[0].location.clear();
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "missing location id should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_BAD_REQUEST),
             "missing location id should return 400");
}

void TestResolveSubscriberTimezoneLocation404() {
    ResetStubs();
    g_state.locationOk = false;
    g_state.locationStatus = Poco::Net::HTTPResponse::HTTP_NOT_FOUND;
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "location 404 should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_NOT_FOUND),
             "location 404 should be forwarded");
}

void TestResolveSubscriberTimezoneLocation500() {
    ResetStubs();
    g_state.locationOk = false;
    g_state.locationStatus = Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR;
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "location 500 should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR),
             "location 500 should be forwarded");
}

void TestResolveSubscriberTimezoneEmptyTimezone() {
    ResetStubs();
    g_state.location.timezone.clear();
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "empty timezone string should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_BAD_REQUEST),
             "empty timezone string should return 400");
}

void TestResolveSubscriberTimezoneInvalidIanaTimezone() {
    ResetStubs();
    g_state.location.timezone = "Invalid/Timezone";
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "invalid IANA timezone string should return false");
    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR),
             "invalid IANA timezone string should return 500");
}

void TestResolveSubscriberTimezoneAsiaKolkata() {
    ResetStubs();
    g_state.location.timezone = "Asia/Kolkata";
    auto &logger = Poco::Logger::get("test_utils");
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string tz;
    Expect(OpenWifi::RESTAPI::ParentalControl::ResolveSubscriberTimezone(handler, "sub1", tz),
           "valid timezone should return true");
    ExpectEq(tz, "Asia/Kolkata", "timezone should be Asia/Kolkata");
}

void TestNormalizeScheduleResponseConvertsMinuteFields() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", 60);
    schedule->set("stop_minute", 90);
    schedule->set("config-raw", MakeStringArray({"remove-me"}));

    Expect(OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "UTC"),
           "schedule normalization should succeed");
    ExpectEq(schedule->getValue<std::string>("start_time"), std::string("01:00"), "start_time conversion");
    ExpectEq(schedule->getValue<std::string>("stop_time"), std::string("01:30"), "stop_time conversion");
    Expect(!schedule->has("start_minute"), "start_minute should be removed");
    Expect(!schedule->has("stop_minute"), "stop_minute should be removed");
    Expect(!schedule->has("config-raw"), "config-raw should be removed");
}

void TestNormalizeScheduleResponseConvertsAsiaKolkata() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", 605);
    schedule->set("stop_minute", 625);
    schedule->set("weekdays", MakeIntArray({0, 1, 2, 3, 4, 5, 6}));

    Expect(OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "Asia/Kolkata"),
           "schedule normalization for Asia/Kolkata should succeed");
    ExpectEq(schedule->getValue<std::string>("start_time"), std::string("15:35"), "start_time conversion in Asia/Kolkata");
    ExpectEq(schedule->getValue<std::string>("stop_time"), std::string("15:55"), "stop_time conversion in Asia/Kolkata");
    Expect(!schedule->has("start_minute"), "start_minute should be removed");
    Expect(!schedule->has("stop_minute"), "stop_minute should be removed");
}

void TestScheduleConversionUtcSundayToKolkataMonday() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", 1200);
    schedule->set("stop_minute", 1260);
    schedule->set("weekdays", MakeIntArray({0}));

    Expect(OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "Asia/Kolkata"),
           "conversion to Asia/Kolkata should succeed");
    ExpectEq(schedule->getValue<std::string>("start_time"), "01:30", "20:00 UTC + 5:30 = 01:30 next day");
    ExpectEq(schedule->getValue<std::string>("stop_time"), "02:30", "21:00 UTC + 5:30 = 02:30 next day");
    auto weekdays = schedule->getArray("weekdays");
    ExpectEq(weekdays->size(), static_cast<std::size_t>(1), "one weekday");
    ExpectEq(weekdays->getElement<int>(0), 1, "Sunday [0] shifted to Monday [1]");
}

void TestScheduleConversionUtcSundayToEtcGmtPlus5Saturday() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", 120);
    schedule->set("stop_minute", 180);
    schedule->set("weekdays", MakeIntArray({0}));

    Expect(OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "Etc/GMT+5"),
           "conversion to Etc/GMT+5 should succeed");
    ExpectEq(schedule->getValue<std::string>("start_time"), "21:00", "02:00 UTC - 5:00 = 21:00 previous day");
    ExpectEq(schedule->getValue<std::string>("stop_time"), "22:00", "03:00 UTC - 5:00 = 22:00 previous day");
    auto weekdays = schedule->getArray("weekdays");
    ExpectEq(weekdays->size(), static_cast<std::size_t>(1), "one weekday");
    ExpectEq(weekdays->getElement<int>(0), 6, "Sunday [0] shifted to Saturday [6]");
}

void TestOvernightScheduleRoundTrip() {
    OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest req;
    req.startMinute = 22 * 60;
    req.stopMinute = 4 * 60;
    req.weekdays = MakeIntArray({5});

    Expect(OpenWifi::RESTAPI::ParentalControl::ConvertScheduleTimesToUtc("Asia/Kolkata", req), "convert to UTC");

    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", req.startMinute);
    schedule->set("stop_minute", req.stopMinute);
    schedule->set("weekdays", req.weekdays);

    Expect(OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "Asia/Kolkata"), "normalize to local");
    ExpectEq(schedule->getValue<std::string>("start_time"), "22:00", "round-trip start_time");
    ExpectEq(schedule->getValue<std::string>("stop_time"), "04:00", "round-trip stop_time");
    auto weekdays = schedule->getArray("weekdays");
    ExpectEq(weekdays->size(), static_cast<std::size_t>(1), "one weekday");
    ExpectEq(weekdays->getElement<int>(0), 5, "round-trip weekday");
}

void TestNormalizeScheduleResponseRejectsMissingMinuteFields() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", 60);
    Expect(!OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "UTC"),
           "missing stop_minute should fail");
}

void TestNormalizeScheduleResponseRejectsOutOfRangeMinute() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", -1);
    schedule->set("stop_minute", 90);
    Expect(!OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "UTC"),
           "negative minute should fail");
}

void TestNormalizeScheduleResponseRejectsNonIntegerField() {
    auto schedule = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    schedule->set("start_minute", "sixty");
    schedule->set("stop_minute", 90);
    Expect(!OpenWifi::RESTAPI::ParentalControl::NormalizeScheduleResponse(schedule, "UTC"),
           "non-integer minute field should fail");
}

void TestBuildScheduleRequestBodyForAppTarget() {
    OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest request;
    request.name = "Homework";
    request.description = std::string("School apps");
    request.enabled = true;
    request.targetKind = "APP";
    request.targetValue = "youtube";
    request.startMinute = 480;
    request.stopMinute = 960;
    request.weekdays = MakeIntArray({1, 2, 3});

    auto body = OpenWifi::RESTAPI::ParentalControl::BuildScheduleRequestBody(request);
    ExpectEq(body.getValue<std::string>("name"), std::string("Homework"), "name should be preserved");
    ExpectEq(body.getValue<std::string>("target_kind"), std::string("APP"), "APP target kind");
    ExpectEq(body.getValue<std::string>("target_value"), std::string("youtube"), "APP target value");
}

void TestBuildScheduleRequestBodyForInternetTargetOmittedAndExplicitNull() {
    // 1. Omitted case
    {
        OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest request;
        request.name = "Internet";
        request.description = std::string("General block");
        request.has_description = true;
        request.enabled = false;
        request.targetKind = "INTERNET";
        request.has_target_value = false;
        request.startMinute = 0;
        request.stopMinute = 60;
        request.weekdays = MakeIntArray({0});

        auto body = OpenWifi::RESTAPI::ParentalControl::BuildScheduleRequestBody(request);
        Expect(!body.has("target_value"), "omitted INTERNET target value should not be present in payload");
    }

    // 2. Explicit null case
    {
        OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest request;
        request.name = "Internet";
        request.description = std::string("General block");
        request.has_description = true;
        request.enabled = false;
        request.targetKind = "INTERNET";
        request.has_target_value = true;
        request.startMinute = 0;
        request.stopMinute = 60;
        request.weekdays = MakeIntArray({0});

        auto body = OpenWifi::RESTAPI::ParentalControl::BuildScheduleRequestBody(request);
        Expect(body.has("target_value") && body.isNull("target_value"), "explicitly null INTERNET target value should be null in payload");
    }
}

void TestBuildScheduleRequestBodyDescriptionOmittedAndExplicitNull() {
    // 1. Omitted case
    {
        OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest request;
        request.name = "No description";
        request.has_description = false;
        request.enabled = true;
        request.targetKind = "INTERNET";
        request.startMinute = 10;
        request.stopMinute = 20;
        request.weekdays = MakeIntArray({0, 1});

        auto body = OpenWifi::RESTAPI::ParentalControl::BuildScheduleRequestBody(request);
        Expect(!body.has("description"), "omitted description should not be present in payload");
    }

    // 2. Explicit null case
    {
        OpenWifi::RESTAPI::ParentalControl::ParsedScheduleRequest request;
        request.name = "Null description";
        request.has_description = true;
        request.description = std::nullopt;
        request.enabled = true;
        request.targetKind = "INTERNET";
        request.startMinute = 10;
        request.stopMinute = 20;
        request.weekdays = MakeIntArray({0, 1});

        auto body = OpenWifi::RESTAPI::ParentalControl::BuildScheduleRequestBody(request);
        Expect(body.has("description") && body.isNull("description"), "explicitly null description should be null in payload");
    }
}

void TestExtractConfigRawSnapshotAllowsMissingResponseWhenOptional() {
    Poco::JSON::Array::Ptr configRaw;
    Expect(OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(nullptr, configRaw, false),
           "optional missing response should pass");
    Expect(!configRaw, "config-raw should remain null");
}

void TestExtractConfigRawSnapshotRejectsMissingResponseWhenRequired() {
    Poco::JSON::Array::Ptr configRaw;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(nullptr, configRaw, true),
           "required missing response should fail");
}

void TestExtractConfigRawSnapshotAcceptsNullConfigRaw() {
    auto response = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    response->set("config-raw", Poco::Dynamic::Var());
    Poco::JSON::Array::Ptr configRaw;

    Expect(OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(response, configRaw, true),
           "null config-raw should be accepted");
    Expect(!configRaw, "config-raw should remain null when response config-raw is null");
}

void TestExtractConfigRawSnapshotAcceptsValidCommands() {
    auto response = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "foo"}));
    configRaw->add(MakeStringArray({"set", "bar", "baz"}));
    response->set("config-raw", configRaw);

    Poco::JSON::Array::Ptr extracted;
    Expect(OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(response, extracted, true),
           "well-formed config-raw should pass");
    Expect(extracted && extracted->size() == 2, "config-raw should be returned");
}

void TestExtractConfigRawSnapshotRejectsInvalidCommandLength() {
    auto response = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"only-one"}));
    response->set("config-raw", configRaw);

    Poco::JSON::Array::Ptr extracted;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(response, extracted, true),
           "command arrays must have length 2 or 3");
}

void TestExtractConfigRawSnapshotRejectsNonStringCommandEntry() {
    auto response = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto badCommand = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    badCommand->add("set");
    badCommand->add(123);
    configRaw->add(badCommand);
    response->set("config-raw", configRaw);

    Poco::JSON::Array::Ptr extracted;
    Expect(!OpenWifi::RESTAPI::ParentalControl::ExtractConfigRawSnapshot(response, extracted, true),
           "command entries must all be strings");
}

void TestGetBlockedClientsClientAccessExpiredRuleSameDay() {
    Poco::DateTime now;
    std::string todayDate = FormatDate(now);
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65.start_date", todayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65.stop_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_6C_C7_EC_DE_10_65.stop_time", "00:00:01"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_6C_C7_EC_DE_10_65.src_mac", "6c:c7:ec:de:10:65"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Expired client access rule (00:00:01) should not block client");
}

void TestGetBlockedClientsClientAccessActiveRule() {
    Poco::DateTime now;
    std::string todayDate = FormatDate(now);
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_date", todayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_10_F1_F2_86_11_DC.src_mac", "10:f1:f2:86:11:dc"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    ExpectEq(blockedMacs.size(), static_cast<std::size_t>(1), "Active rule should produce 1 blocked MAC");
}

void TestGetBlockedClientsGroupScheduleRuleActive() {
    Poco::DateTime now;
    static const std::vector<std::string> names = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    std::string todayWeekday = names[now.dayOfWeek()];

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.weekdays", todayWeekday}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.stop_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    ExpectEq(blockedMacs.size(), static_cast<std::size_t>(1), "Topology blocked clients should include active group schedule rules");
}

void TestGetBlockedClientsMixedRulesAllActiveRulesBlock() {
    Poco::DateTime now;
    std::string todayDate = FormatDate(now);
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));
    static const std::vector<std::string> names = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    std::string todayWeekday = names[now.dayOfWeek()];

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_date", todayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_10_F1_F2_86_11_DC.src_mac", "10:f1:f2:86:11:dc"}));

    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.weekdays", todayWeekday}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.stop_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.src_mac", "5a:f8:57:ca:a5:3e"}));

    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    ExpectEq(blockedMacs.size(), static_cast<std::size_t>(2), "Both active client-access and active recurring schedule rules should affect topology blocked clients");
}

void TestGetBlockedClientsDisabledRulesIgnored() {
    Poco::DateTime now;
    std::string todayDate = FormatDate(now);
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.enabled", "0"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_date", todayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.start_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_10_F1_F2_86_11_DC.stop_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_10_F1_F2_86_11_DC.src_mac", "10:f1:f2:86:11:dc"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Disabled rule (enabled=0) should be ignored");
}

// =========================================================================
// Client-access time window tests
// =========================================================================

void TestGetBlockedClientsClientAccessOvernightWindowActive() {
    Poco::DateTime now;
    std::string yesterdayDate = FormatDate(ShiftDateTime(now, -1));
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", yesterdayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    ExpectEq(blockedMacs.size(), static_cast<std::size_t>(1), "Active overnight client-access window should block client");
}

void TestGetBlockedClientsClientAccessOvernightFutureWindowInactive() {
    Poco::DateTime now;
    std::string tomorrowDate = FormatDate(ShiftDateTime(now, 1));
    std::string dayAfterTomorrowDate = FormatDate(ShiftDateTime(now, 2));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", tomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", dayAfterTomorrowDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Future overnight client-access window should not block client yet");
}

void TestGetBlockedClientsClientAccessOvernightExpiredWindowInactive() {
    Poco::DateTime now;
    std::string twoDaysAgoDate = FormatDate(ShiftDateTime(now, -2));
    std::string yesterdayDate = FormatDate(ShiftDateTime(now, -1));

    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", twoDaysAgoDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", yesterdayDate}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "23:59:59"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "00:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Expired overnight client-access window should not block client");
}

void TestGetBlockedClientsClientAccessIsoActiveRuleCrossMidnight() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-11-25T23:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2026-11-26T01:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
    config->set("config-raw", configRaw);

    const std::string expectedMac = StripMac("aa:bb:cc:dd:ee:ff");

    // 1. Exact start second (23:00:00 UTC) with non-UTC venue (Asia/Kolkata = +05:30)
    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime now(2026, 11, 25, 23, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", now),
               "GetBlockedClients should succeed at exact start");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Rule must be active at exact start second");
        ExpectEq(blocked[expectedMac], std::string("2026-11-26T06:30:00+05:30"),
                 "Asia/Kolkata blocked_until must convert 01:00 UTC to 06:30 IST with +05:30 offset");
    }

    // 2. Post-midnight active window (00:30:00 UTC next calendar day)
    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime now(2026, 11, 26, 0, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", now),
               "GetBlockedClients should succeed after midnight");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Rule must stay active across midnight");
        ExpectEq(blocked[expectedMac], std::string("2026-11-26T06:30:00+05:30"),
                 "Asia/Kolkata blocked_until must match 06:30 IST with +05:30 offset after midnight");
    }

    // 3. UTC fallback formatting when timezoneStr is empty
    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime now(2026, 11, 26, 0, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "", now),
               "GetBlockedClients should succeed with empty timezone");
        ExpectEq(blocked[expectedMac], std::string("2026-11-26T01:00:00Z"),
                 "UTC fallback blocked_until must include Z suffix");
    }
}

void TestGetBlockedClientsClientAccessIsoExpiredRule() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-11-25T23:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2026-11-26T01:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
    config->set("config-raw", configRaw);

    // Exact stop second (nowUtc == stopDt -> exclusive, expired)
    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime exactStop(2026, 11, 26, 1, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", exactStop),
               "GetBlockedClients should succeed at exact stop");
        Expect(blocked.empty(), "ISO rule must be inactive at exact stop second (01:00:00)");
    }

    // Well past stop second
    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime pastStop(2026, 11, 26, 2, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", pastStop),
               "GetBlockedClients should succeed past stop");
        Expect(blocked.empty(), "Expired ISO rule should not block client");
    }
}

void TestGetBlockedClientsClientAccessIsoFutureRule() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-11-25T23:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2026-11-26T01:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
    config->set("config-raw", configRaw);

    std::map<std::string, std::string> blocked;
    Poco::DateTime beforeStart(2026, 11, 25, 22, 59, 59);
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", beforeStart),
           "GetBlockedClients should succeed before start");
    Expect(blocked.empty(), "Future ISO rule should not block client 1s before start");
}

void TestGetBlockedClientsClientAccessIsoYearRollover() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-12-31T23:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2027-01-01T01:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
    config->set("config-raw", configRaw);

    const std::string expectedMac = StripMac("aa:bb:cc:dd:ee:ff");

    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime dec31(2026, 12, 31, 23, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", dec31),
               "GetBlockedClients should succeed on Dec 31");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Year-rollover rule must be active on Dec 31");
        ExpectEq(blocked[expectedMac], std::string("2027-01-01T06:30:00+05:30"),
                 "Year-rollover blocked_until must format local IST with +05:30 offset in 2027");
    }

    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime jan1(2027, 1, 1, 0, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", jan1),
               "GetBlockedClients should succeed on Jan 1");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Year-rollover rule must stay active on Jan 1");
        ExpectEq(blocked[expectedMac], std::string("2027-01-01T06:30:00+05:30"),
                 "Year-rollover blocked_until must stay 2027-01-01T06:30:00+05:30");
    }

    {
        std::map<std::string, std::string> blocked;
        Poco::DateTime exactStop(2027, 1, 1, 1, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", exactStop),
               "GetBlockedClients should succeed at Jan 1 exact stop");
        Expect(blocked.empty(), "Year-rollover rule must expire at exact stop second");
    }
}

void TestGetBlockedClientsPermanentAndLegacyBlockedUntil() {
    const std::string expectedMac = StripMac("aa:bb:cc:dd:ee:ff");

    // 1. Permanent rule -> "indefinite"
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
        config->set("config-raw", configRaw);

        std::map<std::string, std::string> blocked;
        Poco::DateTime now(2026, 11, 26, 0, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", now),
               "GetBlockedClients should succeed for permanent block");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Permanent rule must produce 1 blocked MAC");
        ExpectEq(blocked[expectedMac], std::string("indefinite"), "Permanent rule blocked_until must be indefinite");
    }

    // 2. Legacy 4-field rule (2026-11-25 08:00:00 -> 10:00:00 UTC) -> local Asia/Kolkata 15:30:00
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-11-25"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2026-11-26"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_time", "08:00:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_time", "10:00:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
        config->set("config-raw", configRaw);

        std::map<std::string, std::string> blocked;
        Poco::DateTime activeTime(2026, 11, 25, 9, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "Asia/Kolkata", activeTime),
               "GetBlockedClients should succeed for active legacy rule");
        ExpectEq(blocked.size(), static_cast<std::size_t>(1), "Active legacy rule must produce 1 blocked MAC");
        ExpectEq(blocked[expectedMac], std::string("2026-11-25T15:30:00+05:30"),
                 "Legacy rule blocked_until must convert 10:00 UTC to 15:30 IST with +05:30 offset");

        std::map<std::string, std::string> expired;
        Poco::DateTime stopTime(2026, 11, 25, 10, 0, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, expired, "Asia/Kolkata", stopTime),
               "GetBlockedClients should succeed at legacy exact stop");
        Expect(expired.empty(), "Legacy rule must be inactive at exact stop second");
    }
}

void TestGetBlockedClientsClientAccessIsoRejectsInvalidVariants() {
    Poco::DateTime now;
    std::string validStartIso = FormatIsoDateTime(ShiftDateTime(now, 0, -1));
    std::string validStopIso = FormatIsoDateTime(ShiftDateTime(now, 0, 1));
    std::string validStopDateOnly = FormatDate(ShiftDateTime(now, 1));

    std::string spaceStart = validStartIso;
    spaceStart[10] = ' ';
    std::string spaceStop = validStopIso;
    spaceStop[10] = ' ';

    std::string badSepStart = validStartIso;
    badSepStart[10] = 'X';
    std::string slashStart = validStartIso;
    slashStart[4] = '/';
    slashStart[7] = '/';

    struct InvalidCase {
        std::string label;
        std::string startDate;
        std::string stopDate;
        bool includeStartTime = false;
    };

    const std::vector<InvalidCase> cases = {
        {"space-separated timestamps", spaceStart, spaceStop, false},
        {"bad 'X' delimiter", badSepStart, validStopIso, false},
        {"slash date delimiters", slashStart, validStopIso, false},
        {"fractional seconds", validStartIso + ".123", validStopIso + ".123", false},
        {"UTC 'Z' suffix offset", validStartIso + "Z", validStopIso + "Z", false},
        {"numeric timezone offset", validStartIso + "+05:30", validStopIso + "+05:30", false},
        {"mixed ISO start and date-only stop", validStartIso, validStopDateOnly, false},
        {"mixed ISO dates with start_time", validStartIso, validStopIso, true},
    };

    for (const auto &tc : cases) {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", tc.startDate}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", tc.stopDate}));
        if (tc.includeStartTime) {
            configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_time", "00:00:00"}));
        }
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
        config->set("config-raw", configRaw);

        std::list<std::string> blockedMacs;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs),
               "GetBlockedClients should succeed cleanly on " + tc.label);
        Expect(blockedMacs.empty(), "Invalid/mixed ISO variant (" + tc.label + ") must not be treated as active");
    }
}

void TestGetBlockedClientsNegativeOffsetDstAndInvalidFallback() {
    const std::string expectedMac = StripMac("aa:bb:cc:dd:ee:ff");

    // 1. Negative UTC offset (America/New_York = -05:00 in mid-November) and invalid timezone Z fallback
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", "2026-11-17T02:30:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", "2026-11-17T04:30:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
        config->set("config-raw", configRaw);

        std::map<std::string, std::string> blocked;
        Poco::DateTime now(2026, 11, 17, 2, 30, 0);
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blocked, "America/New_York", now),
               "GetBlockedClients should succeed for America/New_York");
        ExpectEq(blocked[expectedMac], std::string("2026-11-16T23:30:00-05:00"),
                 "America/New_York blocked_until must include -05:00 offset across UTC midnight");

        std::map<std::string, std::string> fallbackBlocked;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, fallbackBlocked, "Invalid/Timezone", now),
               "GetBlockedClients should fall back cleanly on invalid timezone");
        ExpectEq(fallbackBlocked[expectedMac], std::string("2026-11-17T04:30:00Z"),
                 "Invalid timezone fallback blocked_until must format UTC with Z suffix");
    }

    // 2. DST fall-back repeated hour on 2026-11-01 in America/New_York:
    //    05:30:00 UTC -> 01:30:00-04:00 (EDT) vs 06:30:00 UTC -> 01:30:00-05:00 (EST)
    {
        auto makeIsoConfig = [](const std::string &startIso, const std::string &stopIso) {
            auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
            auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
            configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF", "rule"}));
            configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.enabled", "1"}));
            configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.start_date", startIso}));
            configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.stop_date", stopIso}));
            configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_AA_BB_CC_DD_EE_FF.src_mac", "aa:bb:cc:dd:ee:ff"}));
            config->set("config-raw", configRaw);
            return config;
        };

        std::map<std::string, std::string> edtBlocked;
        auto edtConfig = makeIsoConfig("2026-11-01T04:30:00", "2026-11-01T05:30:00");
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(
                   edtConfig, edtBlocked, "America/New_York", Poco::DateTime(2026, 11, 1, 4, 45, 0)),
               "GetBlockedClients should succeed before DST fall-back");
        ExpectEq(edtBlocked[expectedMac], std::string("2026-11-01T01:30:00-04:00"),
                 "First 01:30 AM on DST fall-back must carry -04:00 offset");

        std::map<std::string, std::string> estBlocked;
        auto estConfig = makeIsoConfig("2026-11-01T04:30:00", "2026-11-01T06:30:00");
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(
                   estConfig, estBlocked, "America/New_York", Poco::DateTime(2026, 11, 1, 5, 45, 0)),
               "GetBlockedClients should succeed after DST fall-back");
        ExpectEq(estBlocked[expectedMac], std::string("2026-11-01T01:30:00-05:00"),
                 "Second 01:30 AM on DST fall-back must carry -05:00 offset");
    }
}

void TestGetBlockedClientsGroupScheduleBlockedUntilWithOffset() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.weekdays", "Mon"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.start_time", "22:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.stop_time", "02:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_rule_g1_s1_5a_f8_57_ca_a5_3e.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    const std::string expectedMac = StripMac("5a:f8:57:ca:a5:3e");
    // 2026-11-16 is a Monday; overnight stop is 2026-11-17T02:00:00Z
    Poco::DateTime nowMonUtc(2026, 11, 16, 23, 0, 0);

    std::map<std::string, std::string> istBlocked;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, istBlocked, "Asia/Kolkata", nowMonUtc),
           "GetBlockedClients should succeed for active overnight schedule in Asia/Kolkata");
    ExpectEq(istBlocked[expectedMac], std::string("2026-11-17T07:30:00+05:30"),
             "Schedule blocked_until in Asia/Kolkata must include +05:30 offset");

    std::map<std::string, std::string> nyBlocked;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, nyBlocked, "America/New_York", nowMonUtc),
           "GetBlockedClients should succeed for active overnight schedule in America/New_York");
    ExpectEq(nyBlocked[expectedMac], std::string("2026-11-16T21:00:00-05:00"),
             "Schedule blocked_until in America/New_York must include -05:00 offset");
}

void TestGetBlockedClientsIncompleteRuleMissingEnabled() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule missing enabled should be ignored");
}

void TestGetBlockedClientsIncompleteRuleMissingSectionDeclaration() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule missing section declaration should be ignored");
}

void TestGetBlockedClientsIncompleteRuleMissingDates() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule missing start/stop date should be ignored");
}

void TestGetBlockedClientsIncompleteRuleMissingStopTime() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule missing stop time should be ignored");
}

void TestGetBlockedClientsMalformedDatesOrTimes() {
    // 1. Invalid date (Feb 31)
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-02-31"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
        config->set("config-raw", configRaw);
        std::list<std::string> blockedMacs;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
        Expect(blockedMacs.empty(), "Rule with 2026-02-31 should be ignored");
    }

    // 2. Invalid date (April 31)
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-04-31"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
        config->set("config-raw", configRaw);
        std::list<std::string> blockedMacs;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
        Expect(blockedMacs.empty(), "Rule with 2026-04-31 should be ignored");
    }

    // 3. Invalid hour (25:00:00)
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "25:00:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
        config->set("config-raw", configRaw);
        std::list<std::string> blockedMacs;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
        Expect(blockedMacs.empty(), "Rule with 25:00:00 should be ignored");
    }

    // 4. Invalid time format (12:00)
    {
        auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "12:00"}));
        configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
        configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
        config->set("config-raw", configRaw);
        std::list<std::string> blockedMacs;
        Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
        Expect(blockedMacs.empty(), "Rule with 12:00 should be ignored");
    }
}

void TestGetBlockedClientsIncorrectOperationTypes() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule with incorrect section op should be ignored");

    auto config2 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw2 = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw2->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw2->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw2->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw2->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw2->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw2->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw2->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config2->set("config-raw", configRaw2);

    blockedMacs.clear();
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config2, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule with incorrect scalar field op should be ignored");

    auto config3 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw3 = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw3->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "5a:f8:57:ca:a5:3e"}));
    config3->set("config-raw", configRaw3);

    blockedMacs.clear();
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config3, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule with incorrect MAC list op should be ignored");
}

void TestGetBlockedClientsIncompleteRuleMissingMacs() {
    auto config = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto configRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E", "rule"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.enabled", "1"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_date", "2026-07-21"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_date", "2026-07-22"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.start_time", "08:00:00"}));
    configRaw->add(MakeStringArray({"set", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.stop_time", "18:00:00"}));
    configRaw->add(MakeStringArray({"add_list", "firewall.pc_client_access_5A_F8_57_CA_A5_3E.src_mac", "invalid_mac"}));
    config->set("config-raw", configRaw);

    std::list<std::string> blockedMacs;
    Expect(OpenWifi::RESTAPI::ParentalControl::GetBlockedClients(config, blockedMacs), "GetBlockedClients should return true");
    Expect(blockedMacs.empty(), "Rule without valid MACs should be ignored");
}

void TestValidateAuthPreconditions() {
    auto &logger = Poco::Logger::get("test");
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/group", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateAuthPreconditions(handler, "", "op-1", false),
           "ValidateAuthPreconditions should reject empty subscriberId");

    Expect(!OpenWifi::RESTAPI::ParentalControl::ValidateAuthPreconditions(handler, "sub-1", "", true),
           "ValidateAuthPreconditions should reject empty operatorId when requireOperatorId is true");

    Expect(OpenWifi::RESTAPI::ParentalControl::ValidateAuthPreconditions(handler, "sub-1", "", false),
           "ValidateAuthPreconditions should accept empty operatorId when requireOperatorId is false");

    Expect(OpenWifi::RESTAPI::ParentalControl::ValidateAuthPreconditions(handler, "sub-1", "op-1", true),
           "ValidateAuthPreconditions should accept valid subscriberId and operatorId");
}

void TestStripConfigRawFromMutationResponse() {
    Poco::JSON::Object::Ptr obj = new Poco::JSON::Object();
    obj->set("id", "123");
    obj->set("config-raw", new Poco::JSON::Array());

    Expect(obj->has("config-raw"), "obj should have config-raw initially");
    OpenWifi::RESTAPI::ParentalControl::StripConfigRawFromMutationResponse(obj);
    Expect(!obj->has("config-raw"), "config-raw should be stripped");
}

void TestHandleParentalControlMutationResultOk() {
    auto &logger = Poco::Logger::get("test");
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/group", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
    mutation.success = true;
    mutation.status = Poco::Net::HTTPResponse::HTTP_OK;

    OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
        handler, logger, mutation, "sub-1", "op-1", "target-1", "DoPost", "group", false, "",
        OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::Ok);

    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_OK),
             "HandleParentalControlMutationResult Ok should return HTTP 200");
}

void TestHandleParentalControlMutationResultNullResponseGuard() {
    auto &logger = Poco::Logger::get("test");
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/group", "", response);
    FakeRESTAPIHandler handler(logger, &request, &response);

    OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
    mutation.success = true;
    mutation.status = Poco::Net::HTTPResponse::HTTP_OK;
    mutation.response = nullptr;

    OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
        handler, logger, mutation, "sub-1", "op-1", "target-1", "DoPost", "group", false, "",
        OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObject);

    ExpectEq(static_cast<int>(response.getStatus()), static_cast<int>(Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR),
             "HandleParentalControlMutationResult should return InternalServerError for null response when ReturnObject requested");
}

void TestHandleParentalControlMutationResultBehaviorPreservation() {
    auto &logger = Poco::Logger::get("test");

    auto runTest = [&](const OpenWifi::RESTAPI::ParentalControl::MutationCallResult &mutation,
                       bool configRawReq,
                       OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse respMode,
                       const std::string &tz = "") {
        FakeResponse response;
        FakeRequest request("POST", "/api/v1/test", "", response);
        FakeRESTAPIHandler handler(logger, &request, &response);
        OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
            handler, logger, mutation, "sub-1", "op-1", "target-1", "DoPost", "group", configRawReq, "", respMode, tz);
        return static_cast<int>(response.getStatus());
    };

    // 1. SDK failure forwarding
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m1{false, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, new Poco::JSON::Object()};
    ExpectEq(runTest(m1, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::Ok), 400, "SDK failure forwarding");

    // 2. Missing required config-raw
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m2{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    ExpectEq(runTest(m2, true, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::Ok), 500, "Missing required config-raw");

    // 3. Invalid config-raw type
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m3{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    m3.response->set("config-raw", "not_an_array");
    ExpectEq(runTest(m3, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::Ok), 500, "Invalid config-raw type");

    // 4. Optional missing config-raw
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m4{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    ExpectEq(runTest(m4, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObject), 200, "Optional missing config-raw");

    // 5. Apply failure mapping
    FakeResponse r5; FakeRequest req5("POST", "/", "", r5); FakeRESTAPIHandler h5(logger, &req5, &r5);
    OpenWifi::RESTAPI::ParentalControl::HandleApplyConfigRawResult(h5, OpenWifi::RESTAPI::ParentalControl::ApplyConfigRawResult::MissingOperatorId);
    ExpectEq(static_cast<int>(r5.getStatus()), 403, "Apply failure mapping MissingOperatorId");

    // 6. ReturnObjectWithoutConfigRaw
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m6{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    m6.response->set("config-raw", Poco::Dynamic::Var());
    ExpectEq(runTest(m6, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObjectWithoutConfigRaw), 200, "ReturnObjectWithoutConfigRaw");
    Expect(!m6.response->has("config-raw"), "Strip config-raw");

    // 7. Schedule normalization failure
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m7{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    ExpectEq(runTest(m7, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnNormalizedScheduleObject, "UTC"), 500, "Schedule normalization failure");

    // 8. Schedule normalization success
    OpenWifi::RESTAPI::ParentalControl::MutationCallResult m8{true, Poco::Net::HTTPResponse::HTTP_OK, new Poco::JSON::Object()};
    m8.response->set("start_minute", 480);
    m8.response->set("stop_minute", 1020);
    ExpectEq(runTest(m8, false, OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnNormalizedScheduleObject, "UTC"), 200, "Schedule normalization success");
    Expect(m8.response->has("start_time"), "Normalized response contains start_time");
    Expect(m8.response->has("stop_time"), "Normalized response contains stop_time");
}

void TestForwardParentalControlErrorResponseStandardMapping() {
    FakeResponse response;
    FakeRequest request("GET", "/api/v1/subscribers/sub1/groups/grp1", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "group_not_found");
    errDetails->set("message", "Group not found");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_NOT_FOUND, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_NOT_FOUND, "HTTP status preserved");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 404, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Group not found", "ErrorDescription mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "group_not_found", "ErrorDetails mapped");
}

void TestForwardParentalControlErrorResponseMissingMessageFallback() {
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/subscribers/sub1/groups", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "invalid_request");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 400, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Invalid request", "ErrorDescription derived from code");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "invalid_request", "ErrorDetails mapped");
}

void TestForwardParentalControlErrorResponseKnownCodeUnsafeMessageSanitized() {
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/subscribers/sub1/groups", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "invalid_request");
    errDetails->set("message", "PostgreSQL connection failed at 10.2.3.17:5432");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
    Expect(response.body().find("PostgreSQL") == std::string::npos, "Raw database error not exposed");
    Expect(response.body().find("10.2.3.17") == std::string::npos, "Internal IP not exposed");

    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 400, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Invalid request", "ErrorDescription derived from safe code");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "invalid_request", "ErrorDetails mapped");
}

void TestForwardParentalControlErrorResponseMissingCodeFallback() {
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/subscribers/sub1/groups", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("message", "Validation failed");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 400, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Parental-control service error", "Generic ErrorDescription used for missing code");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "parental_control_error", "Generic ErrorDetails used for missing code");
}

void TestForwardParentalControlErrorResponseStorageFailureSanitized() {
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "storage_failure");
    errDetails->set("message", "PostgreSQL connection failed at 10.2.3.17:5432");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, "HTTP status preserved");
    Expect(response.body().find("PostgreSQL") == std::string::npos, "Raw database error not exposed");
    Expect(response.body().find("10.2.3.17") == std::string::npos, "Internal IP not exposed");

    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 500, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Parental-control service error", "Generic ErrorDescription used");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "parental_control_error", "Generic ErrorDetails used");
}

void TestForwardParentalControlErrorResponseUnknownCodeSanitized() {
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "database_error");
    errDetails->set("message", "internal database detail");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, "HTTP status preserved");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 500, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Parental-control service error", "Generic ErrorDescription used");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "parental_control_error", "Generic ErrorDetails used");
}

void TestForwardParentalControlErrorResponseOversizedCodeSanitized() {
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string longCode(130, 'x');
    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", longCode);
    errDetails->set("message", "Some error");
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
    Expect(response.body().find(longCode) == std::string::npos, "Oversized code not exposed");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 400, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Parental-control service error", "Generic ErrorDescription used");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "parental_control_error", "Generic ErrorDetails used");
}

void TestForwardParentalControlErrorResponseOversizedMessageSanitized() {
    FakeResponse response;
    FakeRequest request("GET", "/test", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    std::string longMessage(1030, 'y');
    Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "invalid_request");
    errDetails->set("message", longMessage);
    downstreamErr->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
        &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
    Expect(response.body().find(longMessage) == std::string::npos, "Oversized message not exposed");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 400, "ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Parental-control service error", "Generic ErrorDescription used");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "parental_control_error", "Generic ErrorDetails used");
}

void TestForwardParentalControlErrorResponseMalformedOrEmptyFallback() {
    // 1. Empty error object
    {
        FakeResponse response;
        FakeRequest request("GET", "/test", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
        downstreamErr->set("error", Poco::JSON::Object::Ptr(new Poco::JSON::Object()));

        OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
            &handler, Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, downstreamErr);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, "HTTP status preserved");
        Expect(response.body().find("ErrorCode") == std::string::npos, "Legacy forwarding used for empty error");
    }

    // 2. Non-object error field
    {
        FakeResponse response;
        FakeRequest request("GET", "/test", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        Poco::JSON::Object::Ptr downstreamErr = new Poco::JSON::Object();
        downstreamErr->set("error", "string_instead_of_object");

        OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
            &handler, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, downstreamErr);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, "HTTP status preserved");
        Expect(response.body().find("ErrorCode") == std::string::npos, "Legacy forwarding used for string error");
    }

    // 3. Null downstream response
    {
        FakeResponse response;
        FakeRequest request("GET", "/test", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        OpenWifi::RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(
            &handler, Poco::Net::HTTPResponse::HTTP_SERVICE_UNAVAILABLE, nullptr);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_SERVICE_UNAVAILABLE, "HTTP status preserved");
    }
}

void TestHandleParentalControlMutationResultFailureForwarding() {
    FakeResponse response;
    FakeRequest request("POST", "/api/v1/subscribers/sub1/groups", "", response);
    Poco::Logger &logger = Poco::Logger::get("TestLogger");
    FakeRESTAPIHandler handler(logger, &request, &response);

    OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
    mutation.success = false;
    mutation.status = Poco::Net::HTTPResponse::HTTP_NOT_FOUND;
    mutation.response = new Poco::JSON::Object();
    Poco::JSON::Object::Ptr errDetails = new Poco::JSON::Object();
    errDetails->set("code", "schedule_not_found");
    errDetails->set("message", "Schedule not found");
    mutation.response->set("error", errDetails);

    OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
        handler, logger, mutation, "sub1", "op1", "sched1", "CreateSchedule", "Schedule", false, "",
        OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObject);

    ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_NOT_FOUND, "Mutation failure status preserved");
    Poco::JSON::Parser parser;
    auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
    ExpectEq(resObj->getValue<int>("ErrorCode"), 404, "Mutation failure ErrorCode mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDescription"), "Schedule not found", "Mutation failure ErrorDescription mapped");
    ExpectEq(resObj->getValue<std::string>("ErrorDetails"), "schedule_not_found", "Mutation failure ErrorDetails mapped");
}

void TestScheduleGroupsGatewayRecoveryAndDownstreamError() {
    auto buildScheduleGroupsResponse = [](bool includeConfigRaw) {
        auto obj = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto links = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        auto link = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        link->set("subscriber_id", "sub1");
        link->set("group_id", "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
        link->set("schedule_id", "22222222-2222-4222-8222-222222222222");
        link->set("created_at", "2026-12-30T00:00:00Z");
        links->add(link);
        obj->set("links", links);

        if (includeConfigRaw) {
            auto cfgRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
            auto cmd = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
            cmd->add("set");
            cmd->add("firewall.pc_rule_g001_s001_internet.enabled");
            cmd->add("1");
            cfgRaw->add(cmd);
            obj->set("config-raw", cfgRaw);
        }
        return obj;
    };

    // 1. Downstream error makes zero gateway configure calls
    {
        ResetStubs();
        g_state.subscriberDevices = {{"olg", "dc62796520cd"}};
        FakeResponse response;
        FakeRequest request("POST", "/api/v1/schedules/22222222-2222-4222-8222-222222222222/groups", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
        mutation.success = false;
        mutation.status = Poco::Net::HTTPResponse::HTTP_NOT_FOUND;
        mutation.response = new Poco::JSON::Object();
        auto errDetails = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        errDetails->set("code", "schedule_not_found");
        errDetails->set("message", "Schedule not found");
        mutation.response->set("error", errDetails);

        OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
            handler, logger, mutation, "sub1", "op1", "22222222-2222-4222-8222-222222222222",
            "DoPost", "schedule_groups", /*configRawRequired=*/true, "",
            OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObjectWithoutConfigRaw);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_NOT_FOUND, "Downstream 404 forwarded");
        ExpectEq(g_state.gatewayConfigureCalls, 0, "Downstream error must trigger zero gateway configure calls");
    }

    // 2. First attempt: downstream succeeds, gateway Configure fails -> client receives 500
    ResetStubs();
    g_state.subscriberDevices = {{"olg", "dc62796520cd"}};
    g_state.gatewayConfigureOk = false;
    g_state.gatewayConfigureStatus = Poco::Net::HTTPResponse::HTTP_BAD_GATEWAY;
    {
        FakeResponse response;
        FakeRequest request("POST", "/api/v1/schedules/22222222-2222-4222-8222-222222222222/groups", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
        mutation.success = true;
        mutation.status = Poco::Net::HTTPResponse::HTTP_OK;
        mutation.response = buildScheduleGroupsResponse(true);

        OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
            handler, logger, mutation, "sub1", "op1", "22222222-2222-4222-8222-222222222222",
            "DoPost", "schedule_groups", /*configRawRequired=*/true, "",
            OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObjectWithoutConfigRaw);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR, "First request reports failure when Configure fails");
        ExpectEq(g_state.gatewayConfigureCalls, 1, "First request attempted Configure once");
    }

    // 3. Retry with existing links + effective snapshot -> Configure succeeds once, links preserved, config-raw stripped
    g_state.gatewayConfigureOk = true;
    g_state.gatewayConfigureStatus = Poco::Net::HTTPResponse::HTTP_OK;
    {
        FakeResponse response;
        FakeRequest request("POST", "/api/v1/schedules/22222222-2222-4222-8222-222222222222/groups", "", response);
        Poco::Logger &logger = Poco::Logger::get("TestLogger");
        FakeRESTAPIHandler handler(logger, &request, &response);

        OpenWifi::RESTAPI::ParentalControl::MutationCallResult mutation;
        mutation.success = true;
        mutation.status = Poco::Net::HTTPResponse::HTTP_OK;
        mutation.response = buildScheduleGroupsResponse(true);

        OpenWifi::RESTAPI::ParentalControl::HandleParentalControlMutationResult(
            handler, logger, mutation, "sub1", "op1", "22222222-2222-4222-8222-222222222222",
            "DoPost", "schedule_groups", /*configRawRequired=*/true, "",
            OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObjectWithoutConfigRaw);

        ExpectEq(response.getStatus(), Poco::Net::HTTPResponse::HTTP_OK, "Retry succeeds");
        ExpectEq(g_state.gatewayConfigureCalls, 2, "Retry submitted Configure once");
        ExpectEq(g_state.configuredSerial, std::string("dc62796520cd"), "Configured OLG gateway serial matches");
        Expect(g_state.configuredObject && g_state.configuredObject->isArray("config-raw"), "Effective config-raw sent to gateway");
        ExpectEq(static_cast<int>(g_state.configuredObject->getArray("config-raw")->size()), 1, "Effective command count matches");

        Poco::JSON::Parser parser;
        auto resObj = parser.parse(response.body()).extract<Poco::JSON::Object::Ptr>();
        Expect(resObj->has("links") && resObj->isArray("links"), "Retry response preserves links");
        ExpectEq(static_cast<int>(resObj->getArray("links")->size()), 1, "Retry response link count matches");
        ExpectEq(resObj->getArray("links")->getObject(0)->getValue<std::string>("group_id"),
                 std::string("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"), "Retry response preserves group_id");
        Expect(!resObj->has("config-raw"), "Retry response strips config-raw");
    }
}

const std::vector<std::pair<std::string, std::function<void()>>> kTests = {
    {"ValidateAuthPreconditions", TestValidateAuthPreconditions},
    {"StripConfigRawFromMutationResponse", TestStripConfigRawFromMutationResponse},
    {"HandleParentalControlMutationResultOk", TestHandleParentalControlMutationResultOk},
    {"HandleParentalControlMutationResultNullResponseGuard", TestHandleParentalControlMutationResultNullResponseGuard},
    {"HandleParentalControlMutationResultBehaviorPreservation", TestHandleParentalControlMutationResultBehaviorPreservation},
    {"ForwardParentalControlErrorResponseStandardMapping", TestForwardParentalControlErrorResponseStandardMapping},
    {"ForwardParentalControlErrorResponseMissingMessageFallback", TestForwardParentalControlErrorResponseMissingMessageFallback},
    {"ForwardParentalControlErrorResponseKnownCodeUnsafeMessageSanitized", TestForwardParentalControlErrorResponseKnownCodeUnsafeMessageSanitized},
    {"ForwardParentalControlErrorResponseMissingCodeFallback", TestForwardParentalControlErrorResponseMissingCodeFallback},
    {"ForwardParentalControlErrorResponseStorageFailureSanitized", TestForwardParentalControlErrorResponseStorageFailureSanitized},
    {"ForwardParentalControlErrorResponseUnknownCodeSanitized", TestForwardParentalControlErrorResponseUnknownCodeSanitized},
    {"ForwardParentalControlErrorResponseOversizedCodeSanitized", TestForwardParentalControlErrorResponseOversizedCodeSanitized},
    {"ForwardParentalControlErrorResponseOversizedMessageSanitized", TestForwardParentalControlErrorResponseOversizedMessageSanitized},
    {"ForwardParentalControlErrorResponseMalformedOrEmptyFallback", TestForwardParentalControlErrorResponseMalformedOrEmptyFallback},
    {"HandleParentalControlMutationResultFailureForwarding", TestHandleParentalControlMutationResultFailureForwarding},
    {"ScheduleGroupsGatewayRecoveryAndDownstreamError", TestScheduleGroupsGatewayRecoveryAndDownstreamError},
    {"GetBlockedClientsIncompleteRuleMissingEnabled", TestGetBlockedClientsIncompleteRuleMissingEnabled},
    {"GetBlockedClientsIncompleteRuleMissingSectionDeclaration", TestGetBlockedClientsIncompleteRuleMissingSectionDeclaration},
    {"GetBlockedClientsIncompleteRuleMissingDates", TestGetBlockedClientsIncompleteRuleMissingDates},
    {"GetBlockedClientsIncompleteRuleMissingStopTime", TestGetBlockedClientsIncompleteRuleMissingStopTime},
    {"GetBlockedClientsMalformedDatesOrTimes", TestGetBlockedClientsMalformedDatesOrTimes},
    {"GetBlockedClientsIncorrectOperationTypes", TestGetBlockedClientsIncorrectOperationTypes},
    {"GetBlockedClientsIncompleteRuleMissingMacs", TestGetBlockedClientsIncompleteRuleMissingMacs},

    {"ParseTimeStringAcceptsMidnight", TestParseTimeStringAcceptsMidnight},
    {"ParseTimeStringAcceptsLastMinuteOfDay", TestParseTimeStringAcceptsLastMinuteOfDay},
    {"ParseTimeStringRejectsNonString", TestParseTimeStringRejectsNonString},
    {"ParseTimeStringRejectsMalformedString", TestParseTimeStringRejectsMalformedString},
    {"ParseTimeStringRejectsHourOutOfRange", TestParseTimeStringRejectsHourOutOfRange},
    {"ParseTimeStringRejectsMinuteOutOfRange", TestParseTimeStringRejectsMinuteOutOfRange},
    {"ValidateWeekdaysAcceptsDistinctWeekdays", TestValidateWeekdaysAcceptsDistinctWeekdays},
    {"ValidateWeekdaysRejectsEmptyArray", TestValidateWeekdaysRejectsEmptyArray},
    {"ValidateWeekdaysRejectsDuplicates", TestValidateWeekdaysRejectsDuplicates},
    {"ValidateWeekdaysRejectsOutOfRangeValue", TestValidateWeekdaysRejectsOutOfRangeValue},
    {"ValidateWeekdaysRejectsNonIntegerValue", TestValidateWeekdaysRejectsNonIntegerValue},
    {"ResolveSubscriberTimezoneNoVenues", TestResolveSubscriberTimezoneNoVenues},
    {"ResolveSubscriberTimezoneMissingLocationId", TestResolveSubscriberTimezoneMissingLocationId},
    {"ResolveSubscriberTimezoneLocation404", TestResolveSubscriberTimezoneLocation404},
    {"ResolveSubscriberTimezoneLocation500", TestResolveSubscriberTimezoneLocation500},
    {"ResolveSubscriberTimezoneEmptyTimezone", TestResolveSubscriberTimezoneEmptyTimezone},
    {"ResolveSubscriberTimezoneInvalidIanaTimezone", TestResolveSubscriberTimezoneInvalidIanaTimezone},
    {"ResolveSubscriberTimezoneAsiaKolkata", TestResolveSubscriberTimezoneAsiaKolkata},
    {"NormalizeScheduleResponseConvertsMinuteFields", TestNormalizeScheduleResponseConvertsMinuteFields},
    {"NormalizeScheduleResponseConvertsAsiaKolkata", TestNormalizeScheduleResponseConvertsAsiaKolkata},
    {"ScheduleConversionUtcSundayToKolkataMonday", TestScheduleConversionUtcSundayToKolkataMonday},
    {"ScheduleConversionUtcSundayToEtcGmtPlus5Saturday", TestScheduleConversionUtcSundayToEtcGmtPlus5Saturday},
    {"OvernightScheduleRoundTrip", TestOvernightScheduleRoundTrip},
    {"NormalizeScheduleResponseRejectsMissingMinuteFields", TestNormalizeScheduleResponseRejectsMissingMinuteFields},
    {"NormalizeScheduleResponseRejectsOutOfRangeMinute", TestNormalizeScheduleResponseRejectsOutOfRangeMinute},
    {"NormalizeScheduleResponseRejectsNonIntegerField", TestNormalizeScheduleResponseRejectsNonIntegerField},
    {"BuildScheduleRequestBodyForAppTarget", TestBuildScheduleRequestBodyForAppTarget},
    {"BuildScheduleRequestBodyForInternetTargetOmittedAndExplicitNull", TestBuildScheduleRequestBodyForInternetTargetOmittedAndExplicitNull},
    {"BuildScheduleRequestBodyDescriptionOmittedAndExplicitNull", TestBuildScheduleRequestBodyDescriptionOmittedAndExplicitNull},
    {"ExtractConfigRawSnapshotAllowsMissingResponseWhenOptional", TestExtractConfigRawSnapshotAllowsMissingResponseWhenOptional},
    {"ExtractConfigRawSnapshotRejectsMissingResponseWhenRequired", TestExtractConfigRawSnapshotRejectsMissingResponseWhenRequired},
    {"ExtractConfigRawSnapshotAcceptsNullConfigRaw", TestExtractConfigRawSnapshotAcceptsNullConfigRaw},
    {"ExtractConfigRawSnapshotAcceptsValidCommands", TestExtractConfigRawSnapshotAcceptsValidCommands},
    {"ExtractConfigRawSnapshotRejectsInvalidCommandLength", TestExtractConfigRawSnapshotRejectsInvalidCommandLength},
    {"ExtractConfigRawSnapshotRejectsNonStringCommandEntry", TestExtractConfigRawSnapshotRejectsNonStringCommandEntry},
    {"GetBlockedClientsClientAccessExpiredRuleSameDay", TestGetBlockedClientsClientAccessExpiredRuleSameDay},
    {"GetBlockedClientsClientAccessActiveRule", TestGetBlockedClientsClientAccessActiveRule},
    {"GetBlockedClientsGroupScheduleRuleActive", TestGetBlockedClientsGroupScheduleRuleActive},
    {"GetBlockedClientsMixedRulesAllActiveRulesBlock", TestGetBlockedClientsMixedRulesAllActiveRulesBlock},
    {"GetBlockedClientsDisabledRulesIgnored", TestGetBlockedClientsDisabledRulesIgnored},
    {"GetBlockedClientsClientAccessOvernightWindowActive", TestGetBlockedClientsClientAccessOvernightWindowActive},
    {"GetBlockedClientsClientAccessOvernightFutureWindowInactive", TestGetBlockedClientsClientAccessOvernightFutureWindowInactive},
    {"GetBlockedClientsClientAccessOvernightExpiredWindowInactive", TestGetBlockedClientsClientAccessOvernightExpiredWindowInactive},
    {"GetBlockedClientsClientAccessIsoActiveRuleCrossMidnight", TestGetBlockedClientsClientAccessIsoActiveRuleCrossMidnight},
    {"GetBlockedClientsClientAccessIsoExpiredRule", TestGetBlockedClientsClientAccessIsoExpiredRule},
    {"GetBlockedClientsClientAccessIsoFutureRule", TestGetBlockedClientsClientAccessIsoFutureRule},
    {"GetBlockedClientsClientAccessIsoYearRollover", TestGetBlockedClientsClientAccessIsoYearRollover},
    {"GetBlockedClientsPermanentAndLegacyBlockedUntil", TestGetBlockedClientsPermanentAndLegacyBlockedUntil},
    {"GetBlockedClientsClientAccessIsoRejectsInvalidVariants", TestGetBlockedClientsClientAccessIsoRejectsInvalidVariants},
    {"GetBlockedClientsNegativeOffsetDstAndInvalidFallback", TestGetBlockedClientsNegativeOffsetDstAndInvalidFallback},
    {"GetBlockedClientsGroupScheduleBlockedUntilWithOffset", TestGetBlockedClientsGroupScheduleBlockedUntilWithOffset},
};

} // namespace

int main() {
    int failures = 0;
    for (const auto &test : kTests) {
        try {
            ResetStubs();
            test.second();
            std::cout << "[PASS] " << test.first << std::endl;
        } catch (const std::exception &e) {
            ++failures;
            std::cerr << "[FAIL] " << test.first << ": " << e.what() << std::endl;
        }
    }

    if (failures != 0) {
        std::cerr << failures << " test(s) failed." << std::endl;
        return 1;
    }

    std::cout << kTests.size() << " test(s) passed." << std::endl;
    return 0;
}

namespace Poco::Util { class Application; }
namespace Poco::Net { class HTTPRequestHandler; }
namespace OpenWifi {
    class RESTAPI_GenericServerAccounting;
    void DaemonPostInitialization(Poco::Util::Application &) {}
    Poco::Net::HTTPRequestHandler* RESTAPI_ExtRouter(const std::string &, std::map<std::string, std::string> &, Poco::Logger &, RESTAPI_GenericServerAccounting &, unsigned long) {
        return nullptr;
    }
    Poco::Net::HTTPRequestHandler* RESTAPI_IntRouter(const std::string &, std::map<std::string, std::string> &, Poco::Logger &, RESTAPI_GenericServerAccounting &, unsigned long) {
        return nullptr;
    }

    SubSystemServer::SubSystemServer(const std::string &Name, const std::string &LoggingPrefix,
                                     const std::string &SubSystemConfigPrefix)
        : Name_(Name), LoggerPrefix_(LoggingPrefix), SubSystemConfigPrefix_(SubSystemConfigPrefix),
          Logger_(std::make_unique<LoggerWrapper>(Poco::Logger::get(LoggingPrefix))) {}

    void SubSystemServer::initialize(Poco::Util::Application &) {}

    bool AllowExternalMicroServices() { return false; }
    bool MicroServiceIsValidAPIKEY(const Poco::Net::HTTPServerRequest &) { return false; }
    bool AuthClient::IsValidApiKey(const std::string &, SecurityObjects::UserInfoAndPolicy &, unsigned long, bool &, bool &, bool &) { return false; }
    bool AuthClient::IsAuthorized(const std::string &, SecurityObjects::UserInfoAndPolicy &, unsigned long, bool &, bool &, bool) { return false; }
}

namespace OpenWifi::Utils {
    std::string FormatIPv6(const std::string &addr) { return addr; }
    bool NormalizeMac(std::string &mac) {
        std::string normalized = StripMac(mac);
        if (!IsNormalizedMac(normalized)) {
            return false;
        }
        mac = normalized;
        return true;
    }
    std::string SerialToMAC(const std::string &serial) { return MacWithColons(StripMac(serial)); }
}
