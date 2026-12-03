// lowpoly.js
//
// Runs lowpoly on the page's canvas, through richc's run.js, and shows how that went in the page's
// status line.

import { runApp } from './richc/run.js';

const canvas = document.getElementById('canvas');
const status = document.getElementById('status');

try {
    if (await runApp('lowpoly', canvas)) {
        status.hidden = true;
    }
    else {
        status.textContent = 'Lowpoly needs WebGL2, which this browser does not have.';
    }
}
catch (error) {
    status.textContent = `Could not start lowpoly: ${error}`;
}
