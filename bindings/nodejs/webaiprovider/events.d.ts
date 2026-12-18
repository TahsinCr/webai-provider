import type { StreamEvent } from "./index";

export const ErrorPolicy: {
  readonly ISOLATE: "isolate";
  readonly RAISE: "raise";
};

export type ErrorPolicyValue = (typeof ErrorPolicy)[keyof typeof ErrorPolicy];

export interface EventEnvelope<TPayload = unknown> {
  readonly name: string;
  readonly resourceId: string;
  readonly relatedId: string | null;
  readonly stream: StreamEvent | null;
  readonly payload: TPayload | null;
  readonly timestampMs: number;
}

export interface EventFilter<TPayload = unknown> {
  name?: string;
  resourceId?: string;
  predicate?: (event: EventEnvelope<TPayload>) => boolean;
  onError?: (error: unknown) => void;
}

export interface EventBusOptions {
  errorPolicy?: ErrorPolicyValue;
}

export class EventBus {
  readonly errorPolicy: ErrorPolicyValue;
  constructor(options?: EventBusOptions);
  subscribe<TPayload = unknown>(
    listener: (event: EventEnvelope<TPayload>) => void | Promise<void>
  ): () => boolean;
  subscribe<TPayload = unknown>(
    filter: EventFilter<TPayload>,
    listener: (event: EventEnvelope<TPayload>) => void | Promise<void>
  ): () => boolean;
  once<TPayload = unknown>(
    listener: (event: EventEnvelope<TPayload>) => void | Promise<void>
  ): () => boolean;
  once<TPayload = unknown>(
    filter: EventFilter<TPayload>,
    listener: (event: EventEnvelope<TPayload>) => void | Promise<void>
  ): () => boolean;
  publish<TPayload = unknown>(
    name: string,
    resourceId?: string,
    relatedId?: string | null,
    stream?: StreamEvent | null,
    payload?: TPayload | null
  ): void;
  subscriberCount(): number;
  clear(): void;
  close(): void;
}
