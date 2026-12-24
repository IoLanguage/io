#!/usr/bin/env node
// Headless browser test runner for Io WASM tests.
// Serves browser/ on a local port, opens test.html in Chromium, reports results.

const { chromium } = require("playwright");
const http = require("http");
const fs = require("fs");
const path = require("path");

const PORT = 0; // auto-assign
const DIR = __dirname;

const MIME = {
	".html": "text/html",
	".js": "text/javascript",
	".wasm": "application/wasm",
};

async function main() {
	// Start static file server
	const server = http.createServer((req, res) => {
		const filePath = path.join(DIR, req.url === "/" ? "test.html" : req.url);
		const ext = path.extname(filePath);
		const mime = MIME[ext] || "application/octet-stream";
		try {
			const data = fs.readFileSync(filePath);
			res.writeHead(200, { "Content-Type": mime });
			res.end(data);
		} catch {
			res.writeHead(404);
			res.end("Not found");
		}
	});

	await new Promise(resolve => server.listen(PORT, resolve));
	const port = server.address().port;

	const browser = await chromium.launch();
	const page = await browser.newPage();

	// Collect console output for debugging
	const logs = [];
	page.on("console", msg => logs.push(msg.text()));
	page.on("pageerror", err => logs.push("PAGE ERROR: " + err.message));

	await page.goto(`http://localhost:${port}/test.html`);

	// Wait for the summary element to have content (tests finished)
	await page.waitForFunction(() => {
		const el = document.getElementById("summary");
		return el && el.textContent.length > 0;
	}, { timeout: 30000 });

	// Extract results
	const summary = await page.textContent("#summary");
	const summaryClass = await page.getAttribute("#summary", "class");
	const failures = await page.$$eval(".test .fail", els =>
		els.map(el => {
			const test = el.closest(".test");
			return {
				name: test.querySelector(".label")?.textContent || "",
				detail: test.querySelector(".detail")?.textContent || "",
			};
		})
	);

	await browser.close();
	server.close();

	// Report
	console.log(summary);
	if (failures.length > 0) {
		console.log("\nFailures:");
		for (const f of failures) {
			console.log(`  FAIL: ${f.name}`);
			if (f.detail) console.log(`        ${f.detail}`);
		}
	}

	if (logs.length > 0) {
		console.log("\nBrowser console:");
		for (const l of logs) console.log("  " + l);
	}

	process.exit(summaryClass === "all-pass" ? 0 : 1);
}

main().catch(e => {
	console.error(e);
	process.exit(1);
});
