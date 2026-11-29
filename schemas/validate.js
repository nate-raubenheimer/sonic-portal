// node validate.js [--coverage] <file>...   (run it through validate.sh, which supplies ajv)
//
// Loads every schema under schemas/ into one ajv (JSON Schema 2020-12, ajv-formats) and checks each file:
//   <dir>.<name>[+<variant>].json   -> schemas/<dir>/<name>.json, when schemas/<dir>/ exists
//   <name>[+<variant>].json         -> schemas/<name>.json
//   a file in a directory named invalid must be REJECTED by its schema; any other file must be accepted.
// An accepted file is also checked against every union (a schema whose oneOf is only $refs) that lists its schema.
// --coverage fails when a schema other than defs.json or a union has no accepted file.
// Prints one line per (file, schema) pair and exits non-zero on any failure.
"use strict";
const fs = require("fs");
const path = require("path");

// npx puts the pinned packages' node_modules/.bin on PATH, but node does not resolve modules from PATH.
const modules = process.env.PATH.split(path.delimiter)
	.map((bin) => path.join(bin, ".."))
	.find((dir) => fs.existsSync(path.join(dir, "ajv", "package.json")) && fs.existsSync(path.join(dir, "ajv-formats")));
if (!modules) {
	console.error("ajv and ajv-formats are not on PATH. Run validate.sh, which installs them through npx.");
	process.exit(2);
}
const Ajv2020 = require(path.join(modules, "ajv/dist/2020")).default;
const addFormats = require(path.join(modules, "ajv-formats")).default;
const draft6 = require(path.join(modules, "ajv/lib/refs/json-schema-draft-06.json"));

const root = path.join(__dirname, "..");
const shown = (file) => path.relative(root, file);
let checked = 0;
let failed = 0;
const fail = (line) => {
	console.log(`FAIL  ${line}`);
	failed++;
};

const schemaFiles = fs
	.readdirSync(__dirname, { recursive: true })
	.filter((f) => f.endsWith(".json") && !f.startsWith(`examples${path.sep}`))
	.map((f) => path.join(__dirname, f))
	.sort();
const ajv = new Ajv2020();
ajv.addMetaSchema(draft6);
addFormats(ajv);
const schemas = new Map(); // file -> parsed schema
for (const file of schemaFiles) {
	const schema = JSON.parse(fs.readFileSync(file, "utf8"));
	schemas.set(file, schema);
	try {
		ajv.addSchema(schema);
	} catch (err) {
		fail(`schema ${shown(file)} does not load: ${err.message}`);
	}
}
const unionsOf = new Map(); // member $id -> union files
for (const [file, schema] of schemas) {
	const refs = Array.isArray(schema.oneOf) && schema.oneOf.every((s) => Object.keys(s).join() === "$ref") ? schema.oneOf : [];
	for (const { $ref } of refs) unionsOf.set($ref, [...(unionsOf.get($ref) ?? []), file]);
}

function schemaFor(file) {
	const name = path.basename(file, ".json").split("+")[0];
	const [dir, ...rest] = name.split(".");
	const inDir = rest.length > 0 && fs.statSync(path.join(__dirname, dir), { throwIfNoEntry: false })?.isDirectory();
	return inDir ? path.join(__dirname, dir, `${rest.join(".")}.json`) : path.join(__dirname, `${name}.json`);
}

function check(schemaFile, file, data, expect) {
	checked++;
	let got;
	let errors = "";
	try {
		const validate = ajv.getSchema(schemas.get(schemaFile).$id);
		got = validate(data) ? "valid" : "invalid";
		if (got === "invalid") errors = ajv.errorsText(validate.errors);
	} catch (err) {
		// A schema that fails to compile is an error, never "invalid".
		got = `error: ${err.message}`;
	}
	if (got === expect) console.log(`ok    ${shown(file)} (${expect}) vs ${shown(schemaFile)}`);
	else fail(`${shown(file)} expected ${expect}, got ${got}, vs ${shown(schemaFile)}${errors && `\n      ${errors}`}`);
}

const args = process.argv.slice(2);
const coverage = args[0] === "--coverage";
const files = coverage ? args.slice(1) : args;
const covered = new Set();
for (const file of files.map((f) => path.resolve(f))) {
	const schemaFile = schemaFor(file);
	if (!schemas.has(schemaFile)) {
		fail(`no schema ${shown(schemaFile)} for ${shown(file)}`);
		continue;
	}
	let data;
	try {
		data = JSON.parse(fs.readFileSync(file, "utf8"));
	} catch (err) {
		fail(`${shown(file)} does not read: ${err.message}`);
		continue;
	}
	const expect = path.basename(path.dirname(file)) === "invalid" ? "invalid" : "valid";
	check(schemaFile, file, data, expect);
	if (expect === "valid") {
		covered.add(schemaFile);
		for (const union of unionsOf.get(schemas.get(schemaFile).$id) ?? []) check(union, file, data, expect);
	}
}

if (coverage) {
	const unions = new Set([...unionsOf.values()].flat());
	for (const file of schemas.keys()) {
		if (path.basename(file) !== "defs.json" && !unions.has(file) && !covered.has(file)) fail(`no example for ${shown(file)}`);
	}
}

console.log(`checked ${checked}, failed ${failed}`);
process.exit(failed === 0 ? 0 : 1);
