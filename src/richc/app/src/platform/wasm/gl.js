// gl.js
//
// richc_app's GL on a web page: the WebGL2 context on the canvas, and the GL functions the GL
// backend imports (gl.h lists them), each forwarded to WebGL2. They are supplied as imports from
// the module richc, under their GL names, with GL's own parameters.
//
// C names GL objects by integer names, and WebGL by objects, so one table holds every object the
// C side has made, by its name. 0 is no object, as in GL: the canvas's framebuffer, or nothing
// bound. Pointers index the module's memory; strings in it are UTF-8 with a length.

const GL_COMPILE_STATUS = 0x8B81;
const GL_LINK_STATUS = 0x8B82;
const GL_INFO_LOG_LENGTH = 0x8B84;

// What texels of each GL type lie in memory as, and for the packed types, that a whole texel is one
// element. WebGL insists on the type's own typed array.
const texelTypes = new Map([
    [0x1400, { array: Int8Array }],                      // GL_BYTE
    [0x1401, { array: Uint8Array }],                     // GL_UNSIGNED_BYTE
    [0x1402, { array: Int16Array }],                     // GL_SHORT
    [0x1403, { array: Uint16Array }],                    // GL_UNSIGNED_SHORT
    [0x1404, { array: Int32Array }],                     // GL_INT
    [0x1405, { array: Uint32Array }],                    // GL_UNSIGNED_INT
    [0x1406, { array: Float32Array }],                   // GL_FLOAT
    [0x140B, { array: Uint16Array }],                    // GL_HALF_FLOAT
    [0x8368, { array: Uint32Array, packed: true }],      // GL_UNSIGNED_INT_2_10_10_10_REV
    [0x8C3B, { array: Uint32Array, packed: true }],      // GL_UNSIGNED_INT_10F_11F_11F_REV
    [0x8C3E, { array: Uint32Array, packed: true }],      // GL_UNSIGNED_INT_5_9_9_9_REV
]);

// How many channels texels of each GL format have.
const formatChannels = new Map([
    [0x1902, 1],  // GL_DEPTH_COMPONENT
    [0x1903, 1],  // GL_RED
    [0x1907, 3],  // GL_RGB
    [0x1908, 4],  // GL_RGBA
    [0x8227, 2],  // GL_RG
    [0x8228, 2],  // GL_RG_INTEGER
    [0x8D94, 1],  // GL_RED_INTEGER
    [0x8D99, 4],  // GL_RGBA_INTEGER
]);

// Make the context on canvas. Call bind with the instance before the module runs.
export function createGl(canvas) {
    // WebGPU's canvas has no depth or stencil buffer and is not multisampled, so neither is ours.
    // Not multisampled matters: the backend copies its own texture to it with blitFramebuffer. It
    // has alpha, premultiplied, for a surface whose alpha mode is premultiplied; an opaque one
    // writes alpha 1. So before the first present, or once the canvas is resized and until the
    // next, the page shows through it, as through a WebGPU canvas not yet drawn to.
    const gl = canvas.getContext('webgl2', {
        alpha: true,
        premultipliedAlpha: true,
        antialias: false,
        depth: false,
        stencil: false,
    });
    let memory = null;

    // WebGL objects by name, and the names freed for reuse. Name 0 is never handed out.
    const objects = [null];
    const freeNames = [];

    // The uniform locations looked up in each program, by the numbers they were given, and the
    // program in use, whose they are when one is set.
    const uniformLocations = new WeakMap();
    let usedProgram = null;

    // A name for object, the next free one.
    function nameOf(object) {
        const name = freeNames.length > 0 ? freeNames.pop() : objects.length;

        objects[name] = object;
        return name;
    }

    // The object called name, or null for 0. A name never made, or deleted, asserts.
    function objectOf(name) {
        const object = objects[name >>> 0];

        console.assert(name === 0 || (object !== undefined && object !== null), 'gl.js: no object called', name);
        return object ?? null;
    }

    // Forget the object called name, returning it so it can be deleted. As in GL, deleting 0 or a
    // name already deleted does nothing, so a name is never freed twice.
    function freeName(name) {
        const object = objects[name >>> 0] ?? null;

        if (object !== null) {
            objects[name] = null;
            freeNames.push(name);
        }
        return object;
    }

    // Make count objects with make, writing their names to the GLuints at pointer.
    function generate(count, pointer, make) {
        const names = new Uint32Array(memory.buffer, pointer >>> 0, count >>> 0);

        for (let i = 0; i < names.length; i++) {
            names[i] = nameOf(make());
        }
    }

    // Delete the count objects whose names are the GLuints at pointer, with remove.
    function deleteAll(count, pointer, remove) {
        for (const name of new Uint32Array(memory.buffer, pointer >>> 0, count >>> 0).slice()) {
            remove(freeName(name));
        }
    }

    // The UTF-8 text of length bytes at pointer. Copied first, as TextDecoder refuses a view of
    // shared memory, which a threaded module's is.
    function textAt(pointer, length) {
        return new TextDecoder().decode(new Uint8Array(memory.buffer, pointer >>> 0, length >>> 0).slice());
    }

    // Write text as UTF-8 into the bufSize bytes at pointer, ended by a 0 and cut short to fit, and
    // the bytes written, not counting the 0, to the GLsizei at length if it is not null.
    function writeLog(text, bufSize, length, pointer) {
        const bytes = new TextEncoder().encode(text);
        const count = Math.max(0, Math.min(bytes.length, bufSize - 1));

        if (bufSize > 0) {
            new Uint8Array(memory.buffer, pointer >>> 0, count + 1).set([...bytes.subarray(0, count), 0]);
        }
        if (length !== 0) {
            new Int32Array(memory.buffer, length >>> 0, 1)[0] = count;
        }
    }

    // The length bytes at pointer, for WebGL to read. Copied if the memory is shared, as WebGL may
    // refuse a view of shared memory, which a threaded module's is.
    function bytesAt(pointer, length) {
        const bytes = new Uint8Array(memory.buffer, pointer >>> 0, length >>> 0);

        return memory.buffer instanceof ArrayBuffer ? bytes : bytes.slice();
    }

    // The texels at pointer, width by height of them with no gaps between rows, as the typed array
    // WebGL wants for GL's format and type. Copied where that array can't be a view of our memory:
    // if it is shared, or pointer isn't aligned for it.
    function texelsAt(pointer, width, height, format, type) {
        const { array, packed } = texelTypes.get(type);
        const count = width * height * (packed ? 1 : formatChannels.get(format));
        const start = pointer >>> 0;

        if (memory.buffer instanceof ArrayBuffer && start % array.BYTES_PER_ELEMENT === 0) {
            return new array(memory.buffer, start, count);
        }

        return new array(new Uint8Array(memory.buffer, start, count * array.BYTES_PER_ELEMENT).slice().buffer);
    }

    // The number of the uniform called name in program, for glUniform1i, or -1 if it has none.
    function uniformLocation(program, name) {
        const location = gl.getUniformLocation(program, name);

        if (location === null) {
            return -1;
        }

        const locations = uniformLocations.get(program) ?? [];

        uniformLocations.set(program, locations);
        return locations.push(location) - 1;
    }

    // The UTF-8 text at pointer, up to the 0 that ends it.
    function cstringAt(pointer) {
        const bytes = new Uint8Array(memory.buffer, pointer >>> 0);

        return textAt(pointer, bytes.indexOf(0));
    }

    // Write value to the GLint at pointer.
    function writeInt(pointer, value) {
        new Int32Array(memory.buffer, pointer >>> 0, 1)[0] = value;
    }

    // A log's GL_INFO_LOG_LENGTH: its UTF-8 bytes and the 0 after them, or 0 if it is empty.
    function logLength(text) {
        return text ? new TextEncoder().encode(text).length + 1 : 0;
    }

    const imports = {
        // The context's id, or 0 if the browser has no WebGL2
        gl_context_id: () => (gl ? 1 : 0),

        // Enable the extension named at name, returning whether there is one
        gl_enable_extension: (name) => (gl.getExtension(cstringAt(name)) !== null ? 1 : 0),

        // Tag the canvas as display-p3 if p3, or srgb, where the browser can, returning whether it
        // is now display-p3. A browser without drawingBufferColorSpace would only gain a property.
        // One that has it but ignores it can't be told apart; Chrome honours it.
        gl_show_display_p3: (p3) => {
            if (!('drawingBufferColorSpace' in WebGL2RenderingContext.prototype)) {
                return 0;
            }

            gl.drawingBufferColorSpace = p3 ? 'display-p3' : 'srgb';
            return gl.drawingBufferColorSpace === 'display-p3' ? 1 : 0;
        },

        glActiveTexture: (texture) => gl.activeTexture(texture),
        glAttachShader: (program, shader) => gl.attachShader(objectOf(program), objectOf(shader)),
        glBindBuffer: (target, buffer) => gl.bindBuffer(target, objectOf(buffer)),
        glBindBufferRange: (target, index, buffer, offset, size) => {
            gl.bindBufferRange(target, index, objectOf(buffer), offset, size);
        },
        glBindFramebuffer: (target, framebuffer) => gl.bindFramebuffer(target, objectOf(framebuffer)),
        glBindSampler: (unit, sampler) => gl.bindSampler(unit, objectOf(sampler)),
        glBindTexture: (target, texture) => gl.bindTexture(target, objectOf(texture)),
        glBindVertexArray: (array) => gl.bindVertexArray(objectOf(array)),
        glBlendColor: (red, green, blue, alpha) => gl.blendColor(red, green, blue, alpha),
        glBlendEquationSeparate: (modeRgb, modeAlpha) => gl.blendEquationSeparate(modeRgb, modeAlpha),
        glBlendFuncSeparate: (srcRgb, dstRgb, srcAlpha, dstAlpha) => gl.blendFuncSeparate(srcRgb, dstRgb, srcAlpha, dstAlpha),
        glBlitFramebuffer: (srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter) => {
            gl.blitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
        },
        glBufferData: (target, size, data, usage) => {
            if (data === 0) {
                gl.bufferData(target, size, usage);
            }
            else {
                gl.bufferData(target, bytesAt(data, size), usage);
            }
        },
        glBufferSubData: (target, offset, size, data) => gl.bufferSubData(target, offset, bytesAt(data, size)),
        glCheckFramebufferStatus: (target) => gl.checkFramebufferStatus(target),
        glClearBufferfv: (buffer, drawbuffer, value) => {
            // Copies, as WebGL may refuse a view of shared memory
            gl.clearBufferfv(buffer, drawbuffer, new Float32Array(memory.buffer, value >>> 0, 4).slice());
        },
        glClearBufferiv: (buffer, drawbuffer, value) => {
            gl.clearBufferiv(buffer, drawbuffer, new Int32Array(memory.buffer, value >>> 0, 4).slice());
        },
        glClearBufferuiv: (buffer, drawbuffer, value) => {
            gl.clearBufferuiv(buffer, drawbuffer, new Uint32Array(memory.buffer, value >>> 0, 4).slice());
        },
        glColorMask: (red, green, blue, alpha) => {
            gl.colorMask(red !== 0, green !== 0, blue !== 0, alpha !== 0);
        },
        glCompileShader: (shader) => gl.compileShader(objectOf(shader)),
        glCopyTexSubImage2D: (target, level, x, y, sourceX, sourceY, width, height) => {
            gl.copyTexSubImage2D(target, level, x, y, sourceX, sourceY, width, height);
        },
        glCreateProgram: () => nameOf(gl.createProgram()),
        glCreateShader: (type) => nameOf(gl.createShader(type)),
        glCullFace: (mode) => gl.cullFace(mode),
        glDeleteBuffers: (count, buffers) => deleteAll(count, buffers, (buffer) => gl.deleteBuffer(buffer)),
        glDeleteFramebuffers: (count, framebuffers) => {
            deleteAll(count, framebuffers, (framebuffer) => gl.deleteFramebuffer(framebuffer));
        },
        glDeleteProgram: (program) => gl.deleteProgram(freeName(program)),
        glDeleteSamplers: (count, samplers) => deleteAll(count, samplers, (sampler) => gl.deleteSampler(sampler)),
        glDeleteShader: (shader) => gl.deleteShader(freeName(shader)),
        glDeleteTextures: (count, textures) => deleteAll(count, textures, (texture) => gl.deleteTexture(texture)),
        glDeleteVertexArrays: (count, arrays) => deleteAll(count, arrays, (array) => gl.deleteVertexArray(array)),
        glDepthFunc: (func) => gl.depthFunc(func),
        glDepthMask: (flag) => gl.depthMask(flag !== 0),
        glDetachShader: (program, shader) => gl.detachShader(objectOf(program), objectOf(shader)),
        glDisable: (cap) => gl.disable(cap),
        glDrawArraysInstanced: (mode, first, count, instanceCount) => {
            gl.drawArraysInstanced(mode, first, count, instanceCount);
        },
        glEnable: (cap) => gl.enable(cap),
        glEnableVertexAttribArray: (index) => gl.enableVertexAttribArray(index),
        glFramebufferTexture2D: (target, attachment, textarget, texture, level) => {
            gl.framebufferTexture2D(target, attachment, textarget, objectOf(texture), level);
        },
        glFramebufferTextureLayer: (target, attachment, texture, level, layer) => {
            gl.framebufferTextureLayer(target, attachment, objectOf(texture), level, layer);
        },
        glFrontFace: (mode) => gl.frontFace(mode),
        glGenBuffers: (count, buffers) => generate(count, buffers, () => gl.createBuffer()),
        glGenFramebuffers: (count, framebuffers) => generate(count, framebuffers, () => gl.createFramebuffer()),
        glGenSamplers: (count, samplers) => generate(count, samplers, () => gl.createSampler()),
        glGenTextures: (count, textures) => generate(count, textures, () => gl.createTexture()),
        glGenVertexArrays: (count, arrays) => generate(count, arrays, () => gl.createVertexArray()),
        glGetError: () => gl.getError(),
        glGetIntegerv: (pname, data) => writeInt(data, gl.getParameter(pname)),
        glGetProgramInfoLog: (program, bufSize, length, infoLog) => {
            writeLog(gl.getProgramInfoLog(objectOf(program)) ?? '', bufSize, length, infoLog);
        },
        glGetProgramiv: (program, pname, params) => {
            const p = objectOf(program);

            console.assert(pname === GL_LINK_STATUS || pname === GL_INFO_LOG_LENGTH, 'glGetProgramiv: pname', pname);
            writeInt(params, pname === GL_LINK_STATUS ? Number(gl.getProgramParameter(p, pname)) :
                logLength(gl.getProgramInfoLog(p)));
        },
        glGetShaderInfoLog: (shader, bufSize, length, infoLog) => {
            writeLog(gl.getShaderInfoLog(objectOf(shader)) ?? '', bufSize, length, infoLog);
        },
        glGetShaderiv: (shader, pname, params) => {
            const s = objectOf(shader);

            console.assert(pname === GL_COMPILE_STATUS || pname === GL_INFO_LOG_LENGTH, 'glGetShaderiv: pname', pname);
            writeInt(params, pname === GL_COMPILE_STATUS ? Number(gl.getShaderParameter(s, pname)) :
                logLength(gl.getShaderInfoLog(s)));
        },
        glGetUniformBlockIndex: (program, name) => gl.getUniformBlockIndex(objectOf(program), cstringAt(name)),
        glGetUniformLocation: (program, name) => uniformLocation(objectOf(program), cstringAt(name)),
        glInvalidateFramebuffer: (target, count, attachments) => {
            gl.invalidateFramebuffer(target, Array.from(new Uint32Array(memory.buffer, attachments >>> 0, count >>> 0)));
        },
        glLinkProgram: (program) => gl.linkProgram(objectOf(program)),
        glPixelStorei: (pname, param) => gl.pixelStorei(pname, param),
        glReadPixels: (x, y, width, height, format, type, pixels) => {
            // Read into a buffer of its own, as WebGL may refuse a view of shared memory. Only RGBA
            // bytes are read, 4 a pixel.
            const bytes = new Uint8Array(width * height * 4);

            gl.readPixels(x, y, width, height, format, type, bytes);
            new Uint8Array(memory.buffer, pixels >>> 0, bytes.length).set(bytes);
        },
        glSamplerParameterf: (sampler, pname, param) => gl.samplerParameterf(objectOf(sampler), pname, param),
        glSamplerParameteri: (sampler, pname, param) => gl.samplerParameteri(objectOf(sampler), pname, param),
        glShaderSource: (shader, count, strings, lengths) => {
            // Every caller passes lengths, as our strings have no terminator
            console.assert(lengths !== 0, 'glShaderSource: no lengths');

            const pointers = new Uint32Array(memory.buffer, strings >>> 0, count >>> 0);
            const sizes = new Int32Array(memory.buffer, lengths >>> 0, count >>> 0);
            let source = '';

            for (let i = 0; i < pointers.length; i++) {
                source += textAt(pointers[i], sizes[i]);
            }
            gl.shaderSource(objectOf(shader), source);
        },
        glTexParameteri: (target, pname, param) => gl.texParameteri(target, pname, param),
        glTexStorage2D: (target, levels, internalFormat, width, height) => {
            gl.texStorage2D(target, levels, internalFormat, width, height);
        },
        glTexStorage3D: (target, levels, internalFormat, width, height, depth) => {
            gl.texStorage3D(target, levels, internalFormat, width, height, depth);
        },
        glTexSubImage2D: (target, level, x, y, width, height, format, type, pixels) => {
            // Rows have no gaps, as the backend sets GL_UNPACK_ALIGNMENT to 1
            gl.texSubImage2D(target, level, x, y, width, height, format, type, texelsAt(pixels, width, height, format, type));
        },
        glTexSubImage3D: (target, level, x, y, z, width, height, depth, format, type, pixels) => {
            const texels = texelsAt(pixels, width, height * depth, format, type);

            gl.texSubImage3D(target, level, x, y, z, width, height, depth, format, type, texels);
        },
        glUniform1i: (location, value) => {
            // As in GL, setting -1, a uniform the program doesn't have, does nothing
            if (location !== -1) {
                gl.uniform1i(uniformLocations.get(usedProgram)[location], value);
            }
        },
        glUniformBlockBinding: (program, blockIndex, blockBinding) => {
            gl.uniformBlockBinding(objectOf(program), blockIndex, blockBinding);
        },
        glUseProgram: (program) => {
            usedProgram = objectOf(program);
            gl.useProgram(usedProgram);
        },
        glVertexAttribDivisor: (index, divisor) => gl.vertexAttribDivisor(index, divisor),
        glVertexAttribPointer: (index, size, type, normalized, stride, pointer) => {
            gl.vertexAttribPointer(index, size, type, normalized !== 0, stride, pointer);
        },
        glViewport: (x, y, width, height) => gl.viewport(x, y, width, height),
    };

    return {
        // False if the browser has no WebGL2
        available: gl !== null,
        imports,

        // Give the functions the instance's memory, which pointers index.
        bind(instance) {
            memory = instance.exports.memory;
        },
    };
}
