/*
 * SPDX-License-Identifier: AGPL-3.0 OR LicenseRef-Commercial
 * Copyright (c) 2025 Infernet Systems Pvt Ltd
 * Portions copyright (c) Telecom Infra Project (TIP), BSD-3-Clause
 */

#include "test_parental_control_test_helpers.h"
#include "RESTAPI/RESTAPI_schedule_groups_list_handler.h"

namespace {

const std::string kValidScheduleId = "22222222-2222-4222-8222-222222222222";
const std::string kValidSubscriberId = "11111111-1111-4111-8111-111111111111";
const std::string kValidOperatorId = "33333333-3333-4333-8333-333333333333";
const std::string kValidGroupId1 = "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa";
const std::string kValidGroupId2 = "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb";

struct ScheduleGroupsHandlerState {
    bool getScheduleGroupsOk = true;
    Poco::Net::HTTPResponse::HTTPStatus getScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Array::Ptr getScheduleGroupsArray = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    Poco::JSON::Object::Ptr getScheduleGroupsError = Poco::JSON::Object::Ptr(new Poco::JSON::Object());

    bool createScheduleGroupsOk = true;
    Poco::Net::HTTPResponse::HTTPStatus createScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_OK;
    Poco::JSON::Object::Ptr createScheduleGroupsResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());

    std::string lastSubscriberId;
    std::string lastOperatorId;
    std::string lastScheduleId;
    std::string lastObjectType;
    bool lastConfigRawRequired = false;
    OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse lastSuccessResponse =
        OpenWifi::RESTAPI::ParentalControl::MutationSuccessResponse::Ok;
    std::vector<std::string> lastGroupIds;
    int getScheduleGroupsCallCount = 0;
    int createScheduleGroupsCallCount = 0;
    int applyCalls = 0;
};

ScheduleGroupsHandlerState g_state;

void ResetState() {
    g_state = ScheduleGroupsHandlerState{};
    g_state.getScheduleGroupsArray = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    g_state.getScheduleGroupsError = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    g_state.createScheduleGroupsResponse = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
}

class TestScheduleGroupsListHandler final : public OpenWifi::RESTAPI_schedule_groups_list_handler {
  public:
    using OpenWifi::RESTAPI_schedule_groups_list_handler::RESTAPI_schedule_groups_list_handler;

    void setParsedBody(const Poco::JSON::Object::Ptr &body) { ParsedBody_ = body; }
};

} // namespace

namespace OpenWifi::RESTAPI::ParentalControl {

bool ValidateAuthPreconditions(RESTAPIHandler &handler, const std::string &subscriberId,
                               const std::string &operatorId, bool requireOperatorId) {
    if (subscriberId.empty()) {
        handler.UnAuthorized(RESTAPI::Errors::InvalidSubscriberId);
        return false;
    }
    if (requireOperatorId && operatorId.empty()) {
        handler.UnAuthorized(RESTAPI::Errors::OperatorIdMustExist);
        return false;
    }
    return true;
}

void ForwardParentalControlErrorResponse(RESTAPIHandler *handler,
                                        Poco::Net::HTTPResponse::HTTPStatus status,
                                        const Poco::JSON::Object::Ptr &downstreamResponse) {
    if (handler != nullptr) {
        handler->ForwardErrorResponse(handler, status, downstreamResponse);
    }
}

void HandleParentalControlMutationResult(RESTAPIHandler &handler,
                                         Poco::Logger &,
                                         const MutationCallResult &mutation,
                                         const std::string &subscriberId,
                                         const std::string &operatorId,
                                         const std::string &applyTargetId,
                                         const std::string &,
                                         const std::string &objectType,
                                         bool configRawRequired,
                                         const std::string &,
                                         MutationSuccessResponse successResponse,
                                         const std::string &) {
    g_state.lastSubscriberId = subscriberId;
    g_state.lastOperatorId = operatorId;
    g_state.lastScheduleId = applyTargetId;
    g_state.lastObjectType = objectType;
    g_state.lastConfigRawRequired = configRawRequired;
    g_state.lastSuccessResponse = successResponse;

    if (!mutation.success) {
        ForwardParentalControlErrorResponse(&handler, mutation.status, mutation.response);
        return;
    }
    Poco::JSON::Object::Ptr response = mutation.response;
    if (!response) {
        handler.InternalError(RESTAPI::Errors::InternalError);
        return;
    }

    // Match production ExtractConfigRawSnapshot + ApplyConfigRawFromMutationResponse semantics.
    Poco::JSON::Array::Ptr configRaw;
    if (!response->has("config-raw")) {
        if (configRawRequired) {
            handler.InternalError(RESTAPI::Errors::InternalError);
            return;
        }
    } else if (!response->isNull("config-raw")) {
        if (!response->isArray("config-raw")) {
            handler.InternalError(RESTAPI::Errors::InternalError);
            return;
        }
        configRaw = response->getArray("config-raw");
        if (!configRaw) {
            handler.InternalError(RESTAPI::Errors::InternalError);
            return;
        }
        for (std::size_t i = 0; i < configRaw->size(); ++i) {
            try {
                auto cmd = configRaw->getArray(i);
                if (!cmd || (cmd->size() != 2 && cmd->size() != 3)) {
                    handler.InternalError(RESTAPI::Errors::InternalError);
                    return;
                }
                for (std::size_t j = 0; j < cmd->size(); ++j) {
                    if (!cmd->get(j).isString()) {
                        handler.InternalError(RESTAPI::Errors::InternalError);
                        return;
                    }
                }
            } catch (...) {
                handler.InternalError(RESTAPI::Errors::InternalError);
                return;
            }
        }
    }

    if (configRaw) {
        g_state.applyCalls++;
    }
    if (successResponse == MutationSuccessResponse::ReturnObjectWithoutConfigRaw && response->has("config-raw")) {
        response->remove("config-raw");
    }
    handler.ReturnObject(*response);
}

} // namespace OpenWifi::RESTAPI::ParentalControl

namespace OpenWifi::SDK::ParentalControl {

bool GetScheduleGroups(RESTAPIHandler *, const std::string &subscriberId,
                       const std::string &scheduleId,
                       Poco::Net::HTTPResponse::HTTPStatus &callStatus,
                       Poco::JSON::Array::Ptr &arrayResponse,
                       Poco::JSON::Object::Ptr &objectResponse) {
    g_state.lastSubscriberId = subscriberId;
    g_state.lastScheduleId = scheduleId;
    g_state.getScheduleGroupsCallCount++;
    callStatus = g_state.getScheduleGroupsStatus;
    arrayResponse = g_state.getScheduleGroupsArray;
    objectResponse = g_state.getScheduleGroupsError;
    return g_state.getScheduleGroupsOk;
}

bool CreateScheduleGroups(RESTAPIHandler *, const std::string &subscriberId,
                          const std::string &scheduleId, const Poco::JSON::Object &body,
                          Poco::Net::HTTPResponse::HTTPStatus &callStatus,
                          Poco::JSON::Object::Ptr &callResponse) {
    g_state.lastSubscriberId = subscriberId;
    g_state.lastScheduleId = scheduleId;
    g_state.lastGroupIds.clear();
    if (body.has("group_ids") && body.isArray("group_ids")) {
        auto arr = body.getArray("group_ids");
        for (std::size_t i = 0; i < arr->size(); ++i) {
            g_state.lastGroupIds.push_back(arr->getElement<std::string>(i));
        }
    }
    g_state.createScheduleGroupsCallCount++;
    callStatus = g_state.createScheduleGroupsStatus;
    callResponse = g_state.createScheduleGroupsResponse;
    return g_state.createScheduleGroupsOk;
}

} // namespace OpenWifi::SDK::ParentalControl

#include "../../src/RESTAPI/RESTAPI_schedule_groups_list_handler.cpp"

namespace {

void TestScheduleGroupsSuccessMixedDeviceCounts() {
    auto g1 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    g1->set("id", "aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
    g1->set("subscriber_id", kValidSubscriberId);
    g1->set("group_config_index", 1);
    g1->set("name", "Kids");
    g1->set("description", "Tablets");
    g1->set("created_at", "2026-06-15T12:00:00Z");
    g1->set("updated_at", "2026-06-15T12:30:00Z");
    g1->set("device_count", 3);
    g_state.getScheduleGroupsArray->add(g1);

    auto g2 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    g2->set("id", "bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb");
    g2->set("subscriber_id", kValidSubscriberId);
    g2->set("group_config_index", 2);
    g2->set("name", "Guests");
    g2->set("description", Poco::Dynamic::Var());
    g2->set("created_at", "2026-06-15T12:00:00Z");
    g2->set("updated_at", "2026-06-15T12:30:00Z");
    g2->set("device_count", 0);
    g_state.getScheduleGroupsArray->add(g2);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_OK,
        nullptr,
        [](const FakeResponse &response) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 1, "SDK called exactly once");
            ExpectEq(g_state.lastSubscriberId, kValidSubscriberId, "subscriber ID matches");
            ExpectEq(g_state.lastScheduleId, kValidScheduleId, "schedule ID matches");

            auto array = ParseArray(response.body());
            ExpectEq(static_cast<int>(array->size()), 2, "array size matches");

            auto item0 = array->getObject(0);
            ExpectEq(item0->getValue<std::string>("id"), std::string("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"), "g1 id");
            ExpectEq(item0->getValue<std::string>("name"), std::string("Kids"), "g1 name");
            ExpectEq(item0->getValue<int>("device_count"), 3, "g1 device_count");
            ExpectEq(item0->getValue<int>("group_config_index"), 1, "g1 group_config_index");
            ExpectEq(item0->getValue<std::string>("description"), std::string("Tablets"), "g1 description");
            Expect(!item0->has("client_mac"), "g1 must not expose client_mac");
            Expect(!item0->has("client_macs"), "g1 must not expose client_macs");

            auto item1 = array->getObject(1);
            ExpectEq(item1->getValue<std::string>("id"), std::string("bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb"), "g2 id");
            ExpectEq(item1->getValue<std::string>("name"), std::string("Guests"), "g2 name");
            ExpectEq(item1->getValue<int>("device_count"), 0, "g2 device_count");
            ExpectEq(item1->getValue<int>("group_config_index"), 2, "g2 group_config_index");
            Expect(item1->isNull("description"), "g2 description is null");
            Expect(!item1->has("client_mac"), "g2 must not expose client_mac");
            Expect(!item1->has("client_macs"), "g2 must not expose client_macs");
        }
    );
}

void TestScheduleGroupsSuccessEmptyList() {
    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_OK,
        nullptr,
        [](const FakeResponse &response) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 1, "SDK called once");
            auto array = ParseArray(response.body());
            ExpectEq(static_cast<int>(array->size()), 0, "array is empty");
            ExpectEq(response.body(), std::string("[]"), "body is empty JSON array");
        }
    );
}

void TestScheduleGroupsRejectsMissingSubscriberId() {
    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        "",
        "",
        Poco::Net::HTTPResponse::HTTP_FORBIDDEN,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 0, "SDK must not be called when subscriber is missing");
        }
    );
}

void TestScheduleGroupsRejectsEmptyScheduleId() {
    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", ""}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_BAD_REQUEST,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 0, "SDK must not be called when schedule_id is empty");
        }
    );
}

void TestScheduleGroupsRejectsMalformedScheduleId() {
    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", "not-a-valid-uuid"}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_BAD_REQUEST,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 0, "SDK must not be called when schedule_id is malformed");
        }
    );
}

void TestScheduleGroupsScheduleNotFound() {
    g_state.getScheduleGroupsOk = false;
    g_state.getScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_NOT_FOUND;
    auto errObj = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    errObj->set("code", "schedule_not_found");
    errObj->set("message", "Schedule not found");
    g_state.getScheduleGroupsError->set("error", errObj);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_NOT_FOUND,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 1, "SDK called");
        }
    );
}

void TestScheduleGroupsForwardsDownstreamFailure() {
    g_state.getScheduleGroupsOk = false;
    g_state.getScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_BAD_GATEWAY;
    g_state.getScheduleGroupsError->set("error", "storage_failure");

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_BAD_GATEWAY,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 1, "SDK called");
        }
    );
}

void TestScheduleGroupsReturnsInternalErrorOnNullArrayResponse() {
    g_state.getScheduleGroupsOk = true;
    g_state.getScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_OK;
    g_state.getScheduleGroupsArray = nullptr;

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_GET,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR,
        nullptr,
        [](const FakeResponse &) {
            ExpectEq(g_state.getScheduleGroupsCallCount, 1, "SDK called");
        }
    );
}

void TestPostScheduleGroupsSuccessAndStripsConfigRaw() {
    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add("AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA");
    groupIds->add(kValidGroupId2);
    body->set("group_ids", groupIds);

    auto links = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto link1 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    link1->set("subscriber_id", kValidSubscriberId);
    link1->set("group_id", kValidGroupId1);
    link1->set("schedule_id", kValidScheduleId);
    link1->set("created_at", "2026-06-15T12:00:00Z");
    links->add(link1);
    g_state.createScheduleGroupsResponse->set("links", links);
    g_state.createScheduleGroupsResponse->set("config-raw", Poco::JSON::Array::Ptr(new Poco::JSON::Array()));

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", "22222222-2222-4222-8222-222222222222"}},
        kValidSubscriberId,
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_OK,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &response) {
            ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
            ExpectEq(g_state.applyCalls, 1, "config-raw applied once");
            Expect(g_state.lastConfigRawRequired, "configRawRequired must be true");
            ExpectEq(g_state.lastGroupIds.size(), static_cast<std::size_t>(2), "two group_ids forwarded");
            ExpectEq(g_state.lastGroupIds[0], kValidGroupId1, "group_id canonicalized to lowercase");
            ExpectEq(g_state.lastGroupIds[1], kValidGroupId2, "second group_id matches");

            auto resp = ParseObject(response.body());
            Expect(resp->has("links"), "response must include links");
            Expect(!resp->has("config-raw"), "config-raw must be stripped from response");
        }
    );
}

void TestPostScheduleGroupsRejectsAuthPreconditions() {
    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add(kValidGroupId1);
    body->set("group_ids", groupIds);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        "",
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_FORBIDDEN,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &) { ExpectEq(g_state.createScheduleGroupsCallCount, 0, "SDK not called"); }
    );

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        "",
        Poco::Net::HTTPResponse::HTTP_FORBIDDEN,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &) { ExpectEq(g_state.createScheduleGroupsCallCount, 0, "SDK not called"); }
    );
}

void TestPostScheduleGroupsRejectsInvalidPayloads() {
    auto expectBadRequest = [](const Poco::JSON::Object::Ptr &body, const std::string &schId = kValidScheduleId) {
        ResetState();
        RunHandlerRequest<TestScheduleGroupsListHandler>(
            Poco::Net::HTTPRequest::HTTP_POST,
            "/api/v1/schedules/x/groups",
            "",
            {{"schedule_id", schId}},
            kValidSubscriberId,
            kValidOperatorId,
            Poco::Net::HTTPResponse::HTTP_BAD_REQUEST,
            [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
            [](const FakeResponse &) { ExpectEq(g_state.createScheduleGroupsCallCount, 0, "SDK must not be called"); }
        );
    };

    // Missing / malformed schedule_id
    auto validBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto validIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    validIds->add(kValidGroupId1);
    validBody->set("group_ids", validIds);
    expectBadRequest(validBody, "");
    expectBadRequest(validBody, "not-a-uuid");

    // Null body
    expectBadRequest(nullptr);

    // Unknown field / singular group_id
    auto unknownBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    unknownBody->set("group_ids", validIds);
    unknownBody->set("extra", "nope");
    expectBadRequest(unknownBody);

    auto singularBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    singularBody->set("group_id", kValidGroupId1);
    expectBadRequest(singularBody);

    // Empty / non-array group_ids
    auto emptyBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    emptyBody->set("group_ids", Poco::JSON::Array::Ptr(new Poco::JSON::Array()));
    expectBadRequest(emptyBody);

    auto nonArrayBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    nonArrayBody->set("group_ids", kValidGroupId1);
    expectBadRequest(nonArrayBody);

    // Null / non-string / invalid UUID entries
    auto badElemBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto badElemArr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    badElemArr->add("bad-uuid");
    badElemBody->set("group_ids", badElemArr);
    expectBadRequest(badElemBody);

    auto nullElemBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto nullElemArr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    nullElemArr->add(Poco::Dynamic::Var());
    nullElemBody->set("group_ids", nullElemArr);
    expectBadRequest(nullElemBody);

    // Case-insensitive duplicate UUIDs
    auto dupBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto dupArr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    dupArr->add("aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa");
    dupArr->add("AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA");
    dupBody->set("group_ids", dupArr);
    expectBadRequest(dupBody);

    // > 20 group IDs
    auto overLimitBody = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto overLimitArr = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    for (int i = 0; i < 21; ++i) {
        std::ostringstream oss;
        oss << "aaaaaaaa-aaaa-4aaa-8aaa-0000000000";
        if (i < 10) oss << "0";
        oss << i;
        overLimitArr->add(oss.str());
    }
    overLimitBody->set("group_ids", overLimitArr);
    expectBadRequest(overLimitBody);
}

void TestPostScheduleGroupsForwardsDownstreamNotFound() {
    g_state.createScheduleGroupsOk = false;
    g_state.createScheduleGroupsStatus = Poco::Net::HTTPResponse::HTTP_NOT_FOUND;
    auto errObj = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    errObj->set("code", "group_not_found");
    errObj->set("message", "Group not found");
    g_state.createScheduleGroupsResponse->set("error", errObj);

    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add(kValidGroupId1);
    body->set("group_ids", groupIds);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_NOT_FOUND,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &) {
            ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
            ExpectEq(g_state.applyCalls, 0, "config-raw must not be applied on error");
        }
    );
}

void TestPostScheduleGroupsFailsWhenConfigRawMissing() {
    g_state.createScheduleGroupsResponse->set("links", Poco::JSON::Array::Ptr(new Poco::JSON::Array()));

    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add(kValidGroupId1);
    body->set("group_ids", groupIds);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &) {
            ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
            ExpectEq(g_state.applyCalls, 0, "gateway must not be called when config-raw is missing");
        }
    );
}

void TestPostScheduleGroupsAcceptsNullConfigRawAsNoOp() {
    auto links = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto link1 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    link1->set("subscriber_id", kValidSubscriberId);
    link1->set("group_id", kValidGroupId1);
    link1->set("schedule_id", kValidScheduleId);
    link1->set("created_at", "2026-06-15T12:00:00Z");
    links->add(link1);
    g_state.createScheduleGroupsResponse->set("links", links);
    g_state.createScheduleGroupsResponse->set("config-raw", Poco::Dynamic::Var());

    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add(kValidGroupId1);
    body->set("group_ids", groupIds);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_OK,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &response) {
            ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
            ExpectEq(g_state.applyCalls, 0, "explicit null config-raw must be a no-op with zero gateway submissions");
            auto resp = ParseObject(response.body());
            Expect(resp->has("links"), "response must preserve links");
            ExpectEq(static_cast<int>(resp->getArray("links")->size()), 1, "links count preserved");
            Expect(!resp->has("config-raw"), "config-raw must be omitted from response");
        }
    );
}

void TestPostScheduleGroupsSubmitsValidNonEmptyConfigRawOnce() {
    auto links = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto link1 = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    link1->set("subscriber_id", kValidSubscriberId);
    link1->set("group_id", kValidGroupId1);
    link1->set("schedule_id", kValidScheduleId);
    link1->set("created_at", "2026-06-15T12:00:00Z");
    links->add(link1);

    auto cfgRaw = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto cmd = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    cmd->add("set");
    cmd->add("firewall.pc_rule_g001_s001_internet.enabled");
    cmd->add("1");
    cfgRaw->add(cmd);

    g_state.createScheduleGroupsResponse->set("links", links);
    g_state.createScheduleGroupsResponse->set("config-raw", cfgRaw);

    auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
    auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    groupIds->add(kValidGroupId1);
    body->set("group_ids", groupIds);

    RunHandlerRequest<TestScheduleGroupsListHandler>(
        Poco::Net::HTTPRequest::HTTP_POST,
        "/api/v1/schedules/x/groups",
        "",
        {{"schedule_id", kValidScheduleId}},
        kValidSubscriberId,
        kValidOperatorId,
        Poco::Net::HTTPResponse::HTTP_OK,
        [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
        [](const FakeResponse &response) {
            ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
            ExpectEq(g_state.applyCalls, 1, "valid non-empty config-raw must submit once");
            auto resp = ParseObject(response.body());
            Expect(resp->has("links"), "response must preserve links");
            ExpectEq(static_cast<int>(resp->getArray("links")->size()), 1, "links count preserved");
            Expect(!resp->has("config-raw"), "config-raw must be omitted from response");
        }
    );
}

void TestPostScheduleGroupsRejectsMalformedConfigRaw() {
    auto runMalformed = [](const Poco::Dynamic::Var &badValue) {
        ResetState();
        g_state.createScheduleGroupsResponse->set("links", Poco::JSON::Array::Ptr(new Poco::JSON::Array()));
        g_state.createScheduleGroupsResponse->set("config-raw", badValue);

        auto body = Poco::JSON::Object::Ptr(new Poco::JSON::Object());
        auto groupIds = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
        groupIds->add(kValidGroupId1);
        body->set("group_ids", groupIds);

        RunHandlerRequest<TestScheduleGroupsListHandler>(
            Poco::Net::HTTPRequest::HTTP_POST,
            "/api/v1/schedules/x/groups",
            "",
            {{"schedule_id", kValidScheduleId}},
            kValidSubscriberId,
            kValidOperatorId,
            Poco::Net::HTTPResponse::HTTP_INTERNAL_SERVER_ERROR,
            [body](TestScheduleGroupsListHandler &h) { h.setParsedBody(body); },
            [](const FakeResponse &) {
                ExpectEq(g_state.createScheduleGroupsCallCount, 1, "SDK called once");
                ExpectEq(g_state.applyCalls, 0, "malformed config-raw must trigger zero gateway submissions");
            }
        );
    };

    // 1. Non-array config-raw
    runMalformed(Poco::Dynamic::Var(std::string("not-an-array")));

    // 2. Command with wrong tuple size (1 element)
    auto oneElemOuter = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto oneElemCmd = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    oneElemCmd->add("set");
    oneElemOuter->add(oneElemCmd);
    runMalformed(oneElemOuter);

    // 3. Command with non-string element
    auto nonStrOuter = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    auto nonStrCmd = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
    nonStrCmd->add("set");
    nonStrCmd->add(123);
    nonStrOuter->add(nonStrCmd);
    runMalformed(nonStrOuter);
}

const std::vector<std::pair<std::string, std::function<void()>>> kTests = {
    {"ScheduleGroupsSuccessMixedDeviceCounts", TestScheduleGroupsSuccessMixedDeviceCounts},
    {"ScheduleGroupsSuccessEmptyList", TestScheduleGroupsSuccessEmptyList},
    {"ScheduleGroupsReturnsInternalErrorOnNullArrayResponse", TestScheduleGroupsReturnsInternalErrorOnNullArrayResponse},
    {"ScheduleGroupsRejectsMissingSubscriberId", TestScheduleGroupsRejectsMissingSubscriberId},
    {"ScheduleGroupsRejectsEmptyScheduleId", TestScheduleGroupsRejectsEmptyScheduleId},
    {"ScheduleGroupsRejectsMalformedScheduleId", TestScheduleGroupsRejectsMalformedScheduleId},
    {"ScheduleGroupsScheduleNotFound", TestScheduleGroupsScheduleNotFound},
    {"ScheduleGroupsForwardsDownstreamFailure", TestScheduleGroupsForwardsDownstreamFailure},
    {"PostScheduleGroupsSuccessAndStripsConfigRaw", TestPostScheduleGroupsSuccessAndStripsConfigRaw},
    {"PostScheduleGroupsRejectsAuthPreconditions", TestPostScheduleGroupsRejectsAuthPreconditions},
    {"PostScheduleGroupsRejectsInvalidPayloads", TestPostScheduleGroupsRejectsInvalidPayloads},
    {"PostScheduleGroupsForwardsDownstreamNotFound", TestPostScheduleGroupsForwardsDownstreamNotFound},
    {"PostScheduleGroupsFailsWhenConfigRawMissing", TestPostScheduleGroupsFailsWhenConfigRawMissing},
    {"PostScheduleGroupsAcceptsNullConfigRawAsNoOp", TestPostScheduleGroupsAcceptsNullConfigRawAsNoOp},
    {"PostScheduleGroupsSubmitsValidNonEmptyConfigRawOnce", TestPostScheduleGroupsSubmitsValidNonEmptyConfigRawOnce},
    {"PostScheduleGroupsRejectsMalformedConfigRaw", TestPostScheduleGroupsRejectsMalformedConfigRaw},
};

} // namespace

int main() {
    int failures = 0;
    for (const auto &test : kTests) {
        try {
            ResetState();
            test.second();
            std::cout << "PASS: " << test.first << "\n";
        } catch (const std::exception &e) {
            failures++;
            std::cerr << "FAIL: " << test.first << " - " << e.what() << "\n";
        }
    }
    return failures != 0 ? 1 : 0;
}
