# Add or change a wire or MCP schema

The JSON Schemas in [`schemas/`](../../schemas/) are the contract between the track, the hub, and the MCP client. The C++ codecs and the hub replies are tested against them. A schema change therefore has three parts: the schema, its examples, and the C++ that reads or writes it.

## Know the rules first

- A new optional field or a new wire message type does not bump the protocol major. A breaking wire change bumps `kProtocolMajor` in [`core/include/sp/wire.h`](../../core/include/sp/wire.h). Readers ignore unknown fields.
- A change to an MCP tool list, description, reply, or prompt waits for the operator's review before merge. The [M1 plan](../plan/m1.md#verification-rules-for-every-pr) calls this the review gate.
- `schemas/` is offered under MIT as well as AGPL. See [CONTRIBUTING.md](../../CONTRIBUTING.md#licence-of-your-contribution).

## Edit the schema

| To change | Edit |
|---|---|
| A track to hub or hub to track message | `schemas/wire/<type>.json` |
| A new wire message | a new `schemas/wire/<type>.json`, and add it to the `oneOf` in [`to_hub.json`](../../schemas/wire/to_hub.json) or [`to_track.json`](../../schemas/wire/to_track.json) |
| An MCP tool's input or output | `schemas/tools/<tool>.input.json` or `schemas/tools/<tool>.output.json` |
| A type shared by several schemas | [`schemas/defs.json`](../../schemas/defs.json) |
| The discovery record | [`schemas/discovery/hub_record.json`](../../schemas/discovery/hub_record.json) |

Every schema is JSON Schema 2020-12 with an `$id` under `https://sonic-portal.dev/schemas/`. Copy the header of a neighbouring file.

## Add examples

[`schemas/validate.sh`](../../schemas/validate.sh) finds a file's schema from its name:

| Example file | Checked against |
|---|---|
| `schemas/examples/<dir>.<name>.json` | `schemas/<dir>/<name>.json` |
| `schemas/examples/<dir>.<name>+<variant>.json` | the same schema. The variant names the case. |
| `schemas/examples/<name>.json` | `schemas/<name>.json` |
| `schemas/examples/invalid/<same names>` | the same schema, which must reject it |

A valid example is also checked against every union that lists its schema. So `wire.hello.json` is checked against `hello.json` and `to_hub.json`.

1. Add or update a valid example for the case you changed, such as `schemas/examples/wire.track_state+trial.json`. Every schema other than `defs.json` and the unions needs at least one valid example.
2. For each rule you add, add an invalid example that breaks only that rule, such as `schemas/examples/invalid/wire.hello+missing_token.json`.

## Validate

Check every example:

```sh
schemas/validate.sh
```

It prints one line per pair and ends with `checked 60, failed 0` (the count grows with the examples). It exits non-zero on any failure. The first run downloads ajv through `npx`.

To check single files, name them:

```sh
schemas/validate.sh schemas/examples/wire.hello.json
```

A failure names the file, the schema, and the reason. A `bye` example without its required `why` field fails like this:

```
FAIL  schemas/examples/wire.bye+no_why.json expected valid, got invalid, vs schemas/wire/bye.json
      data must have required property 'why'
```

## Update the C++

| Schema | C++ to update |
|---|---|
| `schemas/wire/` | the types in [`core/include/sp/wire.h`](../../core/include/sp/wire.h) and the codec in [`core/src/codec/wire_codec.cpp`](../../core/src/codec/wire_codec.cpp) |
| `schemas/tools/` | the types in [`core/include/sp/mcp.h`](../../core/include/sp/mcp.h) and the codec in [`core/src/codec/mcp_codec.cpp`](../../core/src/codec/mcp_codec.cpp) |
| `schemas/tools/<tool>.input.json` | the input schema string for that tool in [`core/src/hub/tool_descriptions.cpp`](../../core/src/hub/tool_descriptions.cpp). It must equal the file without its `$schema`, `$id`, `title`, and `description`. |

Then build and run the tests that read the schemas:

```sh
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure -R '^(schemas\.validate|codec|codec\.schema|hub|hub\.schema)$'
```

What each test checks:

- `schemas.validate` runs `schemas/validate.sh` over every example.
- `codec` parses each `wire.*` and `tools.*` example and serializes it again. `codec.schema` validates what it wrote.
- `hub` builds `sp_status` and `sp_measure` replies, and `hub.schema` validates them against the output schemas. `hub` also checks that `tools/list` carries the input schemas from `schemas/tools/`.

If the fake tracks or fake hub send the message you changed, update [`verify/faketrack.py`](../../verify/faketrack.py) or [`verify/wirehub.py`](../../verify/wirehub.py) too.
