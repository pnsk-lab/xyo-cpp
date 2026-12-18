const fs = require('fs');
const path = require('path');

const parserPath = '/home/nakasyou/Projects/hikkaku-cloud/contexts/scratch-parser';
const parser = require(parserPath);

const input = process.argv[2];
if (!input) {
  console.error('usage: node scripts/validate-with-scratch-parser.js <project.sb3|project.json>');
  process.exit(2);
}

const data = fs.readFileSync(input);
const isJson = path.extname(input) === '.json';
const payload = isJson ? data.toString('utf8') : data;

parser(payload, false, (err, result) => {
  if (err) {
    console.error(JSON.stringify(err, null, 2));
    process.exit(1);
  }
  const project = result[0];
  console.log(`parser ok: version=${project.projectVersion} targets=${project.targets.length}`);
});
