'use strict';
// Deliberately scoped to this fixed entry function, not a JavaScript-wide linter.
// Reject unsupported syntax rather than silently treating it as checked.
const { loadParser } = require('./verify-browser-source-graph.cjs');
const GLOBALS = Object.freeze(['$', 'document', 'Error', 'Number', 'Object']);
function names(pattern, output) {
    if (pattern.type === 'Identifier') output.add(pattern.name);
    else if (pattern.type === 'ObjectPattern') for (const p of pattern.properties) names(p.type === 'RestElement' ? p.argument : p.value, output);
    else if (pattern.type === 'ArrayPattern') for (const p of pattern.elements) if (p) names(p, output);
    else if (pattern.type === 'AssignmentPattern') names(pattern.left, output);
    else if (pattern.type === 'RestElement') names(pattern.argument, output);
    else throw new Error(`Unsupported binding pattern: ${pattern.type}`);
}
function declaration(node, scope) {
    if (node.type === 'VariableDeclaration') for (const d of node.declarations) names(d.id, scope);
    else if (['FunctionDeclaration', 'ClassDeclaration'].includes(node.type) && node.id) scope.add(node.id.name);
}
function checkFixedBinding(source) {
    const ast = loadParser().parse(source, { ecmaVersion: 'latest', sourceType: 'module' });
    const moduleNames = new Set();
    let target;
    for (const raw of ast.body) {
        const node = raw.type === 'ExportNamedDeclaration' || raw.type === 'ExportDefaultDeclaration' ? raw.declaration : raw;
        if (!node) continue;
        if (node.type === 'ImportDeclaration') for (const spec of node.specifiers) moduleNames.add(spec.local.name);
        declaration(node, moduleNames);
        if (node.type === 'FunctionDeclaration' && node.id.name === 'createOfflineBrowserBindings') target = node;
    }
    if (!target) throw new Error('Missing actual fixed browser binding');
    const references = new Set(), free = new Set();
    function ref(name, scopes) {
        if (scopes.some(scope => scope.has(name))) return;
        references.add(name);
        if (!moduleNames.has(name) && !GLOBALS.includes(name)) free.add(name);
    }
    function patternDefaults(node, scopes) {
        if (node.type === 'AssignmentPattern') { visit(node.right, scopes); patternDefaults(node.left, scopes); }
        else if (node.type === 'ObjectPattern') for (const prop of node.properties) {
            if (prop.computed) visit(prop.key, scopes);
            patternDefaults(prop.type === 'RestElement' ? prop.argument : prop.value, scopes);
        }
        else if (node.type === 'ArrayPattern') node.elements.filter(Boolean).forEach(p => patternDefaults(p, scopes));
        else if (node.type === 'RestElement') patternDefaults(node.argument, scopes);
    }
    function fn(node, scopes) {
        const local = new Set();
        if (node.id) local.add(node.id.name);
        node.params.forEach(p => names(p, local));
        const nested = [local, ...scopes];
        node.params.forEach(p => patternDefaults(p, nested));
        visit(node.body, nested);
    }
    function visit(node, scopes) {
        if (!node) return;
        switch (node.type) {
        case 'Identifier': ref(node.name, scopes); break;
        case 'Literal': break;
        case 'BlockStatement': {
            const block = new Set();
            for (const item of node.body) {
                if (item.type === 'VariableDeclaration' && item.kind === 'var') throw new Error('Unsupported var in fixed binding');
                declaration(item, block);
            }
            node.body.forEach(item => visit(item, [block, ...scopes])); break;
        }
        case 'FunctionDeclaration': case 'FunctionExpression': case 'ArrowFunctionExpression': fn(node, scopes); break;
        case 'VariableDeclaration':
            if (node.kind === 'var') throw new Error('Unsupported var in fixed binding');
            for (const d of node.declarations) { patternDefaults(d.id, scopes); visit(d.init, scopes); } break;
        case 'MemberExpression': visit(node.object, scopes); if (node.computed) visit(node.property, scopes); break;
        case 'CallExpression': case 'NewExpression': visit(node.callee, scopes); node.arguments.forEach(n => visit(n, scopes)); break;
        case 'ObjectExpression':
            for (const prop of node.properties) {
                if (prop.type === 'SpreadElement') visit(prop.argument, scopes);
                else { if (prop.computed) visit(prop.key, scopes); visit(prop.value, scopes); }
            } break;
        case 'ArrayExpression': node.elements.forEach(n => visit(n, scopes)); break;
        case 'AssignmentExpression': case 'BinaryExpression': case 'LogicalExpression': visit(node.left, scopes); visit(node.right, scopes); break;
        case 'ExpressionStatement': visit(node.expression, scopes); break;
        case 'ReturnStatement': case 'ThrowStatement': case 'UnaryExpression': case 'UpdateExpression': case 'SpreadElement': visit(node.argument, scopes); break;
        case 'IfStatement': case 'ConditionalExpression': visit(node.test, scopes); visit(node.consequent, scopes); visit(node.alternate, scopes); break;
        default: throw new Error(`Unsupported fixed binding syntax: ${node.type}`);
        }
    }
    fn(target, []);
    if (free.size) throw new Error(`Undeclared fixed binding reference: ${[...free].sort().join(', ')}`);
    return { functionName: target.id.name, scope: 'actual-fixed-binding-free-identifiers-only',
        moduleBindingsReferenced: [...references].filter(name => moduleNames.has(name)).sort(),
        allowedBrowserAndLanguageGlobals: [...GLOBALS],
        runtimeExecuted: false, checksBindingValuesOrInitializationOrder: false };
}
module.exports = { checkFixedBinding };
