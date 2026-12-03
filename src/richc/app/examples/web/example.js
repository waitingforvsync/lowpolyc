// example.js
//
// Runs an example on the page's canvas, through richc's run.js, and shows how that went in the
// page's status line. Each example's page names it in the html element's data-example, and its
// build sits beside the page.

import { runApp } from './richc/run.js';

const name = document.documentElement.dataset.example;
const canvas = document.getElementById('canvas');
const status = document.getElementById('status');

try {
    if (await runApp(name, canvas)) {
        status.hidden = true;
    }
    else {
        status.textContent = 'This example needs WebGL2, which this browser does not have.';
    }
}
catch (error) {
    status.textContent = `Could not start the example: ${error}`;
}
