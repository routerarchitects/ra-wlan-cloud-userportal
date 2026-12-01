# Mango Cloud MDU — OWSUB Requirements Specification

**Version:** 0.1  |  **Status:** For engineering review  
**Target repository:** `routerarchitects/ra-wlan-cloud-userportal`  
**Design baseline:** Mango Cloud MDU – Subscriber Lifecycle and Network Activation Design Specification v0.2 (27 November 2026)

## 1. Purpose and scope

Provide the common subscriber-facing API boundary for Residential and MDU. Route requests to authoritative backend services without becoming a second identity, occupancy, billing or entitlement authority.

This document specifies required behavior, not verified existing functionality. New API paths, schemas and event names are proposed unless identified as existing in the baseline. Implementation details remain subject to contract finalization.

## 2. Functional requirements

### Registration and context

- **MDU-SUB-01:** Expose proposed public `GET /api/v1/mdu/onboarding/{onboardingId}` without subscriber authentication. Resolve onboardingId through the service-authenticated OWPROV onboarding lookup; require an existing, enabled profile that supports MDU registration, then return only explicitly allowlisted public landing information such as propertyName and registrationAvailable. Never return raw/internal OWPROV context, operator/entity IDs, occupancy/apartment-resident records, approved emails, subscriber identities, VLANs, gateway serials, PPSKs or other protected infrastructure/authorization data. Rate-limit and abuse-protect the endpoint; distinguish invalid/disabled/missing context from retryable dependency failure. Invalid context must block MDU registration without Residential fallback, while ordinary login remains independently available without onboardingId. Registration submission must independently revalidate onboarding context, occupancy eligibility and approved email; successful public lookup is neither registration nor network authorization.
- **MDU-SUB-02:** Retain existing registrationId-only Residential signup when permitted; never grant MDU association through Residential path.
- **MDU-SUB-03:** Expose registration start/resume and own progress; pre-auth status/resend must be bound to initiating workflow proof, with public rate limits.

### Authentication and profile

- **MDU-SUB-04:** Reuse existing OAuth2 proxy contract and response schema, including MFA, refresh, recovery and logout. Authentication must not depend on MDU/Billing.
- **MDU-SUB-05:** Validate the original subscriber token through existing OWSEC mechanisms and derive the trusted subscriber UUID. For subscriber-initiated OWPROV and MDU calls, preserve and forward that original token alongside independently authenticated OWSUB service identity wherever the existing token audience/scope contract supports it; OWSUB service authentication alone never authorizes subscriber operations. Return subscriberId, operatorId and subscriberType from trusted records; never substitute browser-supplied subscriber UUID, tenant ID, operator ID, subscriber type or role, or unverified forwarded metadata, for validated identity. Preserve existing independent OWSUB authorization checks and Residential/MDU authentication behavior.
- **MDU-SUB-06:** Distinguish invalid token, denied access, absent profile and dependency outage. Do not infer Residential from unknown/missing profile.

### Dashboard and feature APIs

- **MDU-SUB-07:** Expose own registration status from trusted subscriber identity derived from the validated token, even before occupancy association exists; narrowly scoped pre-auth status uses initiating-workflow proof instead. Block apartment resources, plan purchase and PPSK until registration is complete and relevant authorization holds.
- **MDU-SUB-08:** Route current occupancy, subscription and network summaries through MDU. For authorized subscriber reporting, preserve Billing's distinct purchased expiry (paidUntil), applicable grace duration (gracePeriodSeconds), final authorized internet deadline (accessValidUntil) and current commercial entitlement separately from actual network provisioning status. Do not calculate a deadline, present grace as purchased service or infer active access from an unexpired timestamp. Preserve separate responses/failure handling; five UI calls are a baseline, not a strict architectural constraint.
- **MDU-SUB-09:** Return no-active-occupancy and confirmed no-subscription states distinctly from service failures. Do not expose former apartment details or infer entitlement from billing.
- **MDU-SUB-10:** Preserve network summary fields internetEntitlement, localNetworkEntitlement and provisioningStatus; confirmed initial absence is NONE/NONE/NOT_STARTED (illustrative). An accessValidUntil countdown is not proof of provisioning or authorization and must not show remaining grace as active when occupancy or another authorization is revoked. Do not infer entitlement from payment redirect or expose PPSK, VLAN or raw telemetry in summaries.

### Purchase and security

- **MDU-SUB-11:** Expose eligible plan list, purchase initiation with idempotency key and owned purchase status; forward plan code/version, not trusted client price or tenant/property identifiers.
- **MDU-SUB-12:** Preserve authoritative checkout URL and purchase/payment/subscription/activation status; never treat browser redirect as proof of payment or handle card data/provider credentials.
- **MDU-SUB-13:** Use HTTPS, narrowly scoped independently verifiable service authentication, existing token/secret redaction and safe error mapping. Preserve the original subscriber token for subscriber-facing OWPROV and MDU calls and never log it or replace it with browser-provided identity, tenant, role or operator fields. Continue enforcing subscriber type, ownership and operation authorization at OWSUB independently of downstream services and UI restrictions. Reject MDU subscribers from Residential-only device management/configuration and shared AP, OLG, apartment venue or VLAN administration unless explicitly supported and authorized. Distinguish authenticated subscriber requests from authorized service-owned provisioning/background workflows and explicitly allowlisted pre-authentication registration operations; those non-subscriber workflows use their own service/workflow authorization and must not require an interactive subscriber token. Apply rate limiting and abuse protection to public/pre-auth endpoints. Account/history access remains separate from apartment entitlement; logout is not Wi-Fi disconnection. Return HTTP 403 for authenticated-but-unauthorized operations.

## 3. Interfaces and communication

| OWSUB endpoint | Downstream / behavior |
| --- | --- |
| `POST /api/v1/oauth2` | Existing OWSEC authentication proxy. |
| `POST /api/v1/oauth2?grant_type=refresh_token` | Existing refresh. |
| `GET /api/v1/oauth2?me=true` | Existing authenticated identity. |
| `DELETE /api/v1/oauth2/{token}` | Existing logout; redact token. |
| `GET /api/v1/mdu/onboarding/{onboardingId}` | Proposed public, rate-limited pre-auth lookup; OWSUB resolves via service-authenticated OWPROV call and returns only allowlisted landing information. |
| `POST /api/v1/mdu/registrations` | Explicit pre-auth registration operation with workflow/abuse controls; independently revalidate OWPROV context, occupancy eligibility and approved email through MDU. |
| `GET /api/v1/mdu/registrations/{id}` | Authorized pre-auth or authenticated workflow progress. |
| `GET /api/v1/subscriber/profile` | OWSEC validation → OWPROV profile. |
| `GET /api/v1/mdu/registrations/me` | Protected subscriber operation; forward original token plus OWSUB service identity to MDU. |
| `GET /api/v1/mdu/occupancy/me` | Protected subscriber operation; MDU validates identity and own occupancy. |
| `GET /api/v1/mdu/subscription/me` | Protected subscriber operation; MDU returns authorized Billing summary with commercial state and distinct paidUntil/gracePeriodSeconds/accessValidUntil. |
| `GET /api/v1/mdu/network/me` | Protected subscriber operation; MDU returns independent internet/local entitlement and actual provisioning status; no client-side grace calculation. |
| `GET /api/v1/mdu/plans` | Protected subscriber operation; MDU returns catalogue eligible for validated occupancy/operator. |
| `POST /api/v1/mdu/purchases` | Protected subscriber operation; original token plus service identity and Idempotency-Key. |
| `GET /api/v1/mdu/purchases/{purchaseId}` | Protected subscriber operation; MDU enforces purchase ownership. |

Illustrative public onboarding response:
```json
{"propertyName":"Sunrise Apartments","registrationAvailable":true}
```

New paths are proposed. Protected requests use the original Bearer token; OWSUB forwards it to subscriber-facing OWPROV and MDU calls alongside existing service authentication when contract-compatible. Public onboarding and authorized pre-auth registration operations are distinct and never inherit subscriber authorization. Map 401 invalid/expired/revoked identity, 403 denied scope/type/ownership, 404 absent owned resource or invalid onboarding context, 409 conflict/stale terms, 429 rate limited and 503 retryable dependency unavailable as applicable; exact public schema, rate limits and error mapping remain subject to contract finalization.

## 4. Data ownership and persistence

No new dashboard database or duplicated authoritative records. Preserve existing Residential data and session contracts; MDU owns workflow data.

## 5. Dependencies and implementation boundaries

OWSEC authentication, OWPROV context/profile, MDU feature authorization and orchestration. Billing/Lago are not direct subscriber-facing purchase endpoints. Preserve existing Residential API behavior.

## 6. Acceptance criteria

| ID | Scenario and expected result |
| --- | --- |
| AC-SUB-01 | Valid onboardingId returns only allowlisted public landing information without subscriber authentication; invalid/disabled/missing context prevents MDU registration and never falls back to Residential (R02–R03). |
| AC-SUB-02 | Residential registration/login remains compatible (R01, L01). |
| AC-SUB-03 | Ordinary MDU/Residential login works without onboardingId or successful onboarding resolution; dependency failure offers retry rather than fallback (L02, L06). |
| AC-SUB-04 | Own pending registration visible before association; apartment/PPSK/purchase denied (D03). |
| AC-SUB-05 | Missing profile never selects Residential (D01). |
| AC-SUB-06 | No occupancy restricted; no plan valid; network and subscription failures independent (D04, D06, D09). |
| AC-SUB-07 | Cross-subscriber purchase/status requests denied; browser-supplied subscriber identity, type or operator scope cannot override validated identity (P02, D11). |
| AC-SUB-08 | Idempotency key preserved, purchase progress separate from activation (P05–P06). |
| AC-SUB-09 | Move-out denies former apartment access and token failure prevents protected requests (D12–D13). |
| AC-SUB-10 | MDU subscribers cannot access Residential-only APIs using valid authentication tokens. Existing Residential API behavior remains unchanged. |
| AC-SUB-11 | Valid OWSUB service authentication without required valid subscriber identity does not authorize subscriber-initiated OWPROV or MDU operations; invalid, expired or revoked subscriber credentials are rejected downstream. |
| AC-SUB-12 | Forwarded subscriber tokens use HTTPS and existing redaction protections; authorized Residential, PMS, pre-auth registration and service-owned/background provisioning workflows remain compatible without an interactive subscriber token. |
| AC-SUB-13 | MDU subscribers cannot administer shared infrastructure or access another subscriber/operator's resources through OWSUB. |
| AC-SUB-14 | Subscriber A cannot access Subscriber B's registration, occupancy, purchase, subscription, network or PPSK information; browser-supplied UUID, tenant, role or operator scope cannot override trusted identity. |
| AC-SUB-15 | Public onboarding lookup never discloses occupancy, approved email, subscriber or protected infrastructure data and is protected by rate limiting/abuse controls. |
| AC-SUB-16 | OWPROV unavailability returns a retryable failure, and disabling a profile after landing lookup causes independent registration revalidation to reject submission. |
| AC-SUB-17 | Existing explicitly authorized Residential registration remains compatible; missing onboardingId never silently selects Residential registration. |
| AC-SUB-18 | Subscription summary preserves distinct paidUntil, gracePeriodSeconds and accessValidUntil, while network summary independently reports provisioning; dashboard dates never prove active access or successful payment. |
| AC-SUB-19 | Occupancy revocation during grace suppresses any active-access implication, and duplicate/delayed entitlement data cannot cause OWSUB to calculate or extend the authoritative deadline. |

## 7. Contract finalization / open items

Existing OWSUB proxy/SDK code can forward the original Authorization Bearer token and existing OWSEC validation includes subscriber-token validation. Confirm that the subscriber token's intended audience/scope permits both OWPROV and MDU validation while OWSUB service identity remains independently authenticated. If not, finalize that existing contract rather than weakening validation or introducing an unverified MDU-specific delegation/token mechanism. Finalize subscription/network summary field names, date formatting and suppression behavior after authorization loss; OWSUB must not calculate grace. Also finalize the public onboarding allowlist/schema, rate limits, error mapping, cache policy, registration workflow proof and timeout/refresh behavior. Detailed PPSK/device/invoice APIs remain in their respective workflows.
