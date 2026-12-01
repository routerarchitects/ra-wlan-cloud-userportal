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
- **MDU-SUB-05:** Validate the original subscriber token through existing OWSEC mechanisms, derive the trusted subscriber UUID and request the authorized OWPROV profile. For subscriber-facing OWPROV calls, preserve and forward that original token alongside independently authenticated OWSUB service identity wherever the existing token audience/scope contract supports it. Return subscriberId, operatorId and subscriberType from trusted records; never substitute browser-supplied identity, type or operator scope for validated credentials.
- **MDU-SUB-06:** Distinguish invalid token, denied access, absent profile and dependency outage. Do not infer Residential from unknown/missing profile.

### Dashboard and feature APIs

- **MDU-SUB-07:** Expose own registration status by authenticated UUID even before occupancy association exists. Block apartment resources, plan purchase and PPSK until registration complete and relevant authorization holds.
- **MDU-SUB-08:** Route current occupancy, subscription and network summaries through MDU. Preserve separate responses and failure handling; five UI calls are a baseline, not a strict architectural constraint.
- **MDU-SUB-09:** Return no-active-occupancy and confirmed no-subscription states distinctly from service failures. Do not expose former apartment details or infer entitlement from billing.
- **MDU-SUB-10:** Preserve network summary fields internetEntitlement, localNetworkEntitlement and provisioningStatus; confirmed initial absence is NONE/NONE/NOT_STARTED (illustrative). Do not expose PPSK, VLAN or raw telemetry in summaries.

### Purchase and security

- **MDU-SUB-11:** Expose eligible plan list, purchase initiation with idempotency key and owned purchase status; forward plan code/version, not trusted client price or tenant/property identifiers.
- **MDU-SUB-12:** Preserve authoritative checkout URL and purchase/payment/subscription/activation status; never treat browser redirect as proof of payment or handle card data/provider credentials.
- **MDU-SUB-13:** Use HTTPS, narrowly scoped service authentication, existing token/secret redaction and safe error mapping. Preserve the original subscriber token when calling subscriber-facing OWPROV operations, while keeping service authentication independently verifiable; never log it or replace it with browser-provided identity/operator fields. Continue enforcing subscriber type, ownership and operation authorization at OWSUB independently of OWPROV and UI restrictions. Reject MDU subscribers from Residential-only device management/configuration and shared AP, OLG, apartment venue or VLAN administration unless explicitly supported and authorized. Distinguish subscriber-initiated calls from authorized service-owned provisioning workflows. Account/history access remains separate from apartment entitlement; logout is not Wi-Fi disconnection. Return HTTP 403 for authenticated-but-unauthorized operations.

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

New paths are proposed. Protected requests use the original Bearer token; OWSUB forwards it to subscriber-facing OWPROV calls alongside existing service authentication when contract-compatible. Map 401 invalid/expired/revoked identity, 403 denied scope/type/ownership, 404 absent owned resource, 409 conflict/stale terms and 503 dependency unavailable as applicable.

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
| AC-SUB-07 | Cross-subscriber purchase/status requests denied; browser-supplied subscriber identity, type or operator scope cannot override validated identity (P02, D11). |
| AC-SUB-08 | Idempotency key preserved, purchase progress separate from activation (P05–P06). |
| AC-SUB-09 | Move-out denies former apartment access and token failure prevents protected requests (D12–D13). |
| AC-SUB-10 | MDU subscribers cannot access Residential-only APIs using valid authentication tokens. Existing Residential API behavior remains unchanged. |
| AC-SUB-11 | Valid OWSUB service authentication without required valid subscriber identity does not authorize a subscriber-initiated OWPROV operation; invalid, expired or revoked subscriber credentials are rejected downstream. |
| AC-SUB-12 | Forwarded subscriber tokens use HTTPS and existing redaction protections; authorized Residential and service-owned provisioning workflows remain compatible. |
| AC-SUB-13 | MDU subscribers cannot administer shared infrastructure or access another subscriber/operator's resources through OWSUB. |

## 7. Contract finalization / open items

Existing OWSUB proxy/SDK code can forward the original Authorization Bearer token and existing OWSEC validation includes subscriber-token validation. Confirm that the subscriber token's intended audience/scope permits OWPROV validation while OWSUB service identity remains independently authenticated. If not, finalize that existing contract rather than weakening validation or introducing an unverified MDU-specific delegation/token mechanism. Finalize new OpenAPI paths/schemas, error mapping, workflow proof and timeout/refresh behavior. Detailed PPSK/device/invoice APIs remain in their respective workflows.
