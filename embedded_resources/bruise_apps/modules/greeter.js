// Demo user module: loaded via require('greeter') from require_demo.js
module.exports = {
  value: 42,
  hello: function () {
    return 'hello from greeter module';
  },
};
