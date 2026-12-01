import { execFileSync } from "node:child_process";
import { mkdir, readFile, writeFile, copyFile } from "node:fs/promises";
import path from "node:path";

const root = process.cwd();
const tracked = execFileSync("git", ["ls-files", "-z"], { encoding: "utf8" })
  .split("\0").filter(Boolean);

const rules = [
  { label: "C++", ext: [".cpp", ".hpp", ".cc", ".hh", ".cxx", ".hxx"] },
  { label: "Objective-C++", ext: [".mm", ".m"] },
  { label: "C", ext: [".c", ".h"] },
  { label: "Python", ext: [".py"] },
  { label: "Shell", ext: [".sh"] },
  { label: "CMake", ext: ["CMakeLists.txt", ".cmake"] },
  { label: "YAML", ext: [".yml", ".yaml"] }
];

const sourceFiles = tracked.filter((file) => {
  if (file.startsWith("external/") || file.startsWith("build/") || file.startsWith("public/")) return false;
  if (file.includes("__pycache__") || file.endsWith(".pyc")) return false;
  return rules.some((rule) => rule.ext.some((ext) => file.endsWith(ext)));
});

const languages = {};
const fileStats = [];
let totalLines = 0;
for (const file of sourceFiles) {
  const content = await readFile(path.join(root, file), "utf8");
  const lines = content.length ? content.split(/\r\n|\n|\r/).length - (content.endsWith("\n") ? 1 : 0) : 0;
  const rule = rules.find((r) => r.ext.some((ext) => file.endsWith(ext)));
  languages[rule.label] ??= { files: 0, lines: 0 };
  languages[rule.label].files++;
  languages[rule.label].lines += lines;
  totalLines += lines;
  fileStats.push({ path: file, lines });
}

const commitsRaw = execFileSync("git", [
  "log", "-8", "--date=iso-strict",
  "--pretty=format:%h%x1f%s%x1f%ad"
], { encoding: "utf8" });
const commits = commitsRaw.split("\n").filter(Boolean).map((row) => {
  const [hash, message, date] = row.split("\x1f");
  return { hash, message, date };
});

const stats = {
  generatedAt: new Date().toISOString(),
  branch: execFileSync("git", ["rev-parse", "--abbrev-ref", "HEAD"], { encoding: "utf8" }).trim(),
  commit: execFileSync("git", ["rev-parse", "HEAD"], { encoding: "utf8" }).trim(),
  totalLines,
  sourceFiles: sourceFiles.length,
  languages: Object.entries(languages).map(([name, value]) => ({ name, ...value })).sort((a, b) => b.lines - a.lines),
  largestFiles: fileStats.sort((a, b) => b.lines - a.lines).slice(0, 8),
  commits
};

await mkdir(path.join(root, "public"), { recursive: true });
const privateDir = path.join(root, "public", "intelxe-private-7f2c9a61d4e8b305c7a19f62e0b4d83a");
await mkdir(privateDir, { recursive: true });
await copyFile(path.join(root, "index.html"), path.join(privateDir, "index.html"));
await writeFile(path.join(privateDir, "stats.json"), JSON.stringify(stats, null, 2));

// The public root intentionally contains no dashboard content.
await writeFile(path.join(root, "public/index.html"), `<!doctype html><html lang="ru"><head><meta charset="utf-8"><meta name="robots" content="noindex,nofollow,noarchive"><title>Not found</title></head><body>Not found.</body></html>`);
await writeFile(path.join(root, "public/robots.txt"), "User-agent: *\\nDisallow: /\\n");
console.log(`IntelXe dashboard: ${totalLines.toLocaleString()} source lines across ${sourceFiles.length} files`);
