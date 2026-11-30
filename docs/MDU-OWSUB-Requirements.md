# Mango Cloud MDU — OWSUB Requirements Specification

**Version:** 0.1  |  **Status:** For engineering review  
**Target repository:** `routerarchitects/ra-wlan-cloud-userportal`  
**Design baseline:** Mango Cloud MDU – Subscriber Lifecycle and Network Activation Design Specification v0.2 (27 November 2026)

## 1. Purpose and scope

Provide the common subscriber-facing API boundary for Residential and MDU. Route requests to authoritative backend services without becoming a second identity, occupancy, billing or entitlement authority.

This document specifies required behavior, not verified existing functionality. New API paths, schemas and event names are proposed unless identified as existing in the baseline. Implementation details remain subject to contract finalization.

## 2. Functional requirements

### Registration and context

- **MDU-SUB-01:** Resolve onboardingId via OWPROV server-side; forward trusted MDU context, apartment identifier and email to MDU. Reject invalid/disabled/conflicting context without Residential fallback.
- **MDU-SUB-02:** Retain existing registrationId-only Residential signup when permitted; never grant MDU association through Residential path.
- **MDU-SUB-03:** Expose registration start/resume and own progress; pre-auth status/resend must be bound to initiating workflow proof, with public rate limits.

### Authentication and profile

- **MDU-SUB-04:** Reuse existing OAuth2 proxy contract and response schema, including MFA, refresh, recovery and logout. Authentication must not depend on MDU/Billing.
- **MDU-SUB-05:** Validate OWSEC token, derive trusted subscriber UUID and request authorized OWPROV profile. Return subscriberId, operatorId, subscriberType; never accept client-selected identity.
- **MDU-SUB-06:** Distinguish invalid token, denied access, absent profile and dependency outage. Do not infer Residential from unknown/missing profile.

### Dashboard and feature APIs

- **MDU-SUB-07:** Expose own registration status by authenticated UUID even before occupancy association exists. Block apartment resources, plan purchase and PPSK until registration complete and relevant authorization holds.
- **MDU-SUB-08:** Route current occupancy, subscription and network summaries through MDU. Preserve separate responses and failure handling; five UI calls are a baseline, not a strict architectural constraint.
- **MDU-SUB-09:** Return no-active-occupancy and confirmed no-subscription states distinctly from service failures. Do not expose former apartment details or infer entitlement from billing.
- **MDU-SUB-10:** Preserve network summary fields internetEntitlement, localNetworkEntitlement and provisioningStatus; confirmed initial absence is NONE/NONE/NOT_STARTED (illustrative). Do not expose PPSK, VLAN or raw telemetry in summaries.

### Purchase and security

- **MDU-SUB-11:** Expose eligible plan list, purchase initiation with idempotency key and owned purchase status; forward plan code/version, not trusted client price or tenant/property identifiers.
- **MDU-SUB-12:** Preserve authoritative checkout URL and purchase/payment/subscription/activation status; never treat browser redirect as proof of payment or handle card data/provider credentials.
- **MDU-SUB-13:** Use HTTPS, narrowly scoped authenticated service calls, token redaction, safe error mapping and current backend authorization. Account/history access is separate from apartment entitlement; logout is not Wi-Fi disconnection. Enforce subscriber-type authorization for existing Residential-only APIs using the trusted subscriberType obtained from OWPROV. Reject MDU subscribers from accessing Residential-only device management, configuration and network administration APIs unless explicitly supported and authorized for MDU. Apply authorization at the API level, independently of UI restrictions. Return HTTP 403 for unauthorized operations.

## 3. Interfaces and communication

| OWSUB endpoint | Downstream / behavior |
| --- | --- |
| `POST /api/v1/oauth2` | Existing OWSEC authentication proxy. |
| `POST /api/v1/oauth2?grant_type=refresh_token` | Existing refresh. |
| `GET /api/v1/oauth2?me=true` | Existing authenticated identity. |
| `DELETE /api/v1/oauth2/{token}` | Existing logout; redact token. |
| `POST /api/v1/mdu/registrations` | OWPROV context resolution → MDU registration. |
| `GET /api/v1/mdu/registrations/{id}` | Authorized pre-auth or authenticated workflow progress. |
| `GET /api/v1/subscriber/profile` | OWSEC validation → OWPROV profile. |
| `GET /api/v1/mdu/registrations/me` | MDU own workflow status. |
| `GET /api/v1/mdu/occupancy/me` | MDU verified occupancy. |
| `GET /api/v1/mdu/subscription/me` | MDU → Billing subscription summary. |
| `GET /api/v1/mdu/network/me` | MDU network summary. |
| `GET /api/v1/mdu/plans` | MDU eligible plan catalogue. |
| `POST /api/v1/mdu/purchases` | MDU purchase; Idempotency-Key. |
| `GET /api/v1/mdu/purchases/{purchaseId}` | MDU owned purchase progress. |

New paths are proposed. Protected requests use Bearer token; map 401 invalid identity, 403 denied scope, 404 absent owned resource, 409 conflict/stale terms, 503 dependency unavailable as applicable.

## 4. Data ownership and persistence

No new dashboard database or duplicated authoritative records. Preserve existing Residential data and session contracts; MDU owns workflow data.

## 5. Dependencies and implementation boundaries

OWSEC authentication, OWPROV context/profile, MDU feature authorization and orchestration. Billing/Lago are not direct subscriber-facing purchase endpoints. Preserve existing Residential API behavior.

## 6. Acceptance criteria

| ID | Scenario and expected result |
| --- | --- |
| AC-SUB-01 | Valid onboarding context routes to MDU; invalid context never falls back (R02–R03). |
| AC-SUB-02 | Residential registration/login remains compatible (R01, L01). |
| AC-SUB-03 | MDU login works without onboardingId and during MDU/Billing outage (L02, L06). |
| AC-SUB-04 | Own pending registration visible before association; apartment/PPSK/purchase denied (D03). |
| AC-SUB-05 | Missing profile never selects Residential (D01). |
| AC-SUB-06 | No occupancy restricted; no plan valid; network and subscription failures independent (D04, D06, D09). |
| AC-SUB-07 | Cross-subscriber purchase/status requests denied; no client identity override (P02, D11). |
| AC-SUB-08 | Idempotency key preserved, purchase progress separate from activation (P05–P06). |
| AC-SUB-09 | Move-out denies former apartment access and token failure prevents protected requests (D12–D13). |
| AC-SUB-10 | MDU subscribers cannot access Residential-only APIs using valid authentication tokens. Existing Residential API behavior remains unchanged. |

## 7. Contract finalization / open items

Finalize new OpenAPI paths/schemas, error mapping, workflow proof, internal service authentication and timeout/refresh behavior. Detailed PPSK/device/invoice APIs remain in their respective workflows.
