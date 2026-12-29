/*
 * SPDX-License-Identifier: AGPL-3.0 OR LicenseRef-Commercial
 * Copyright (c) 2025 Infernet Systems Pvt Ltd
 * Portions copyright (c) Telecom Infra Project (TIP), BSD-3-Clause
 */

#include "RESTAPI_schedule_groups_list_handler.h"
#include "RESTAPI_parental_control_utils.h"
#include "fmt/format.h"
#include "framework/utils.h"
#include "sdks/SDK_parental_control.h"
#include "Poco/JSON/Stringifier.h"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace OpenWifi {

	namespace {
		constexpr std::size_t kMaxBulkGroups = 20;
	}

	void RESTAPI_schedule_groups_list_handler::DoGet() {
		if (UserInfo_.userinfo.id.empty()) {
			return UnAuthorized(RESTAPI::Errors::InvalidSubscriberId);
		}

		const auto scheduleId = GetBinding("schedule_id", "");
		if (scheduleId.empty()) {
			return BadRequest(RESTAPI::Errors::MissingUUID);
		}
		if (!Utils::ValidUUID(scheduleId)) {
			return BadRequest(RESTAPI::Errors::UnknownId);
		}

		Poco::Net::HTTPResponse::HTTPStatus callStatus;
		Poco::JSON::Array::Ptr arrayResponse;
		Poco::JSON::Object::Ptr errorResponse;

		if (!SDK::ParentalControl::GetScheduleGroups(this, UserInfo_.userinfo.id, scheduleId,
		                                             callStatus, arrayResponse, errorResponse)) {
			return RESTAPI::ParentalControl::ForwardParentalControlErrorResponse(this, callStatus, errorResponse);
		}

		if (!arrayResponse) {
			return InternalError(RESTAPI::Errors::InternalError);
		}

		std::ostringstream ss;
		Poco::JSON::Stringifier::condense(*arrayResponse, ss);
		return ReturnRawJSON(ss.str());
	}

	void RESTAPI_schedule_groups_list_handler::DoPost() {
		if (!RESTAPI::ParentalControl::ValidateAuthPreconditions(*this, UserInfo_.userinfo.id, UserInfo_.userinfo.owner, true)) {
			return;
		}

		const auto scheduleId = GetBinding("schedule_id", "");
		if (scheduleId.empty()) {
			return BadRequest(RESTAPI::Errors::MissingUUID);
		}
		if (!Utils::ValidUUID(scheduleId)) {
			return BadRequest(RESTAPI::Errors::UnknownId);
		}

		if (!ParsedBody_) {
			return BadRequest(RESTAPI::Errors::InvalidJSONDocument);
		}

		std::vector<std::string> names;
		ParsedBody_->getNames(names);
		for (const auto &name : names) {
			if (name != "group_ids") {
				return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "Unknown field: " + name);
			}
		}

		if (!ParsedBody_->has("group_ids") || ParsedBody_->isNull("group_ids") || !ParsedBody_->isArray("group_ids")) {
			return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "group_ids is required and must be an array");
		}

		auto groupIdsArray = ParsedBody_->getArray("group_ids");
		if (!groupIdsArray || groupIdsArray->size() == 0) {
			return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "group_ids must contain at least one group ID");
		}
		if (groupIdsArray->size() > kMaxBulkGroups) {
			return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "group_ids must not exceed 20 group IDs");
		}

		std::unordered_set<std::string> seenIds;
		auto downstreamGroupIdsArray = Poco::JSON::Array::Ptr(new Poco::JSON::Array());
		for (std::size_t i = 0; i < groupIdsArray->size(); ++i) {
			if (groupIdsArray->isNull(i) || !groupIdsArray->get(i).isString()) {
				return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "Each element in group_ids must be a string");
			}
			std::string id = groupIdsArray->getElement<std::string>(i);
			if (!Utils::ValidUUID(id)) {
				return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "invalid UUID in group_ids");
			}
			std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) {
				return static_cast<char>(std::tolower(c));
			});
			if (!seenIds.insert(id).second) {
				return BadRequest(RESTAPI::Errors::MissingOrInvalidParameters, "duplicate UUID in group_ids");
			}
			downstreamGroupIdsArray->add(id);
		}

		std::string canonicalScheduleId = scheduleId;
		std::transform(canonicalScheduleId.begin(), canonicalScheduleId.end(), canonicalScheduleId.begin(), [](unsigned char c) {
			return static_cast<char>(std::tolower(c));
		});

		Poco::JSON::Object downstreamBody;
		downstreamBody.set("group_ids", downstreamGroupIdsArray);

		RESTAPI::ParentalControl::MutationCallResult mutation;
		mutation.success = SDK::ParentalControl::CreateScheduleGroups(
		    this, UserInfo_.userinfo.id, canonicalScheduleId, downstreamBody, mutation.status, mutation.response);

		return RESTAPI::ParentalControl::HandleParentalControlMutationResult(
		    *this, Logger(), mutation, UserInfo_.userinfo.id, UserInfo_.userinfo.owner,
		    canonicalScheduleId, "DoPost", "schedule_groups", /*configRawRequired=*/true,
		    fmt::format("subscriber={} schedule={}", UserInfo_.userinfo.id, canonicalScheduleId),
		    RESTAPI::ParentalControl::MutationSuccessResponse::ReturnObjectWithoutConfigRaw);
	}

} // namespace OpenWifi
